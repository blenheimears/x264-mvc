/* Depths of the 3D planes (offset sequences) of Blu-ray 3D. GPL-2.0-or-later.
 * Takes the same input as 3DPlaneForge: a fixed depth, a sweep, a JSON batch job,
 * plane JSON and OFS files, and gives the same depth for every picture. */
#include "planes.h"
#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../common/osdep.h"

#define EMPTY 0x80      /* no depth: direction 1, value 0 */
#define MAX_DEPTH 127
#define MAX_NESTING 64

typedef struct
{
    int used;
    uint8_t *data;      /* one byte per picture; bit 7: negative */
    int64_t size, space;
    int64_t given;      /* pictures of an imported plane, -1: not imported */
    uint8_t fill;       /* after the end of data */
    int interval, low, high, cur, dir, held; /* sweep, if interval > 0 */
} plane_t;

struct x264_mvc_planes_t
{
    plane_t p[X264_MVC_PLANES];
    int64_t frames;     /* expected length of the video, 0: unknown */
};

static int fail( const char *fmt, ... )
{
    va_list ap;
    fprintf( stderr, "x264 MVC [error]: 3D planes: " );
    va_start( ap, fmt );
    vfprintf( stderr, fmt, ap );
    va_end( ap );
    fprintf( stderr, "\n" );
    return -1;
}
#define FAIL( ... ) return fail( __VA_ARGS__ )

static uint8_t depth_byte( int d ) { return d > 0 ? d : 0x80 | -d; }

/* Depth 0 marks an empty plane and is no valid depth. */
static int check_depth( int64_t value, int force, const char *what, int *depth )
{
    if( value < -MAX_DEPTH || value > MAX_DEPTH )
        FAIL( "%s: depth must be -%d..%d", what, MAX_DEPTH, MAX_DEPTH );
    if( !value && !force )
        FAIL( "%s: depth 0 marks an empty plane and is not a valid depth (--mvc-plane-force writes +1)", what );
    *depth = value ? value : 1;
    return 0;
}

static int claim( x264_mvc_planes_t *s, int64_t plane, const char *what )
{
    if( plane < 0 || plane >= X264_MVC_PLANES )
        FAIL( "%s: plane must be 0..%d", what, X264_MVC_PLANES - 1 );
    if( s->p[plane].used )
        FAIL( "%s: plane %d is given twice", what, (int)plane );
    s->p[plane] = (plane_t){ .used = 1, .given = -1, .fill = EMPTY };
    return 0;
}

static int set_fixed( x264_mvc_planes_t *s, int64_t plane, int depth, const char *what )
{
    if( claim( s, plane, what ) ) return -1;
    s->p[plane].fill = depth_byte( depth );
    return 0;
}

static int set_sweep( x264_mvc_planes_t *s, int64_t plane, int low, int high, int interval, const char *what )
{
    if( low == high ) return set_fixed( s, plane, low, what );
    if( claim( s, plane, what ) ) return -1;
    plane_t *p = &s->p[plane];
    p->low = low < high ? low : high; /* a batch job may name them in any order */
    p->high = low < high ? high : low;
    p->interval = interval;
    p->dir = 1;
    p->cur = p->low > 0 ? p->low : p->high < 0 ? p->high : 1; /* starts at the screen, or next to it */
    return 0;
}

/* Up and down between the limits, one step per interval, never at 0. */
static uint8_t sweep_next( plane_t *p )
{
    uint8_t byte = depth_byte( p->cur );
    if( ++p->held < p->interval ) return byte;
    p->held = 0;
    if( p->dir > 0 ? p->cur >= p->high : p->cur <= p->low )
    {
        p->dir = -p->dir;
        p->cur += p->dir;
        /* 3DPlaneForge skips 0 in the direction it came from. */
        if( !p->cur ) p->cur = -p->dir;
        return byte;
    }
    p->cur += p->dir;
    if( !p->cur ) p->cur = p->dir;
    return byte;
}

static int parse_int( const char **s, int64_t *value )
{
    char *end;
    errno = 0;
    *value = strtoll( *s, &end, 10 );
    if( errno || end == *s || **s == ' ' || **s == '+' ) return -1;
    *s = end;
    return 0;
}

/* "5", "0-3", "0,2,7" or "0-3,7", up to a colon or the end. */
static int parse_planes( const char **spec, int *list )
{
    const char *s = *spec;
    int n = 0;
    for( ;; )
    {
        int64_t a, b;
        if( parse_int( &s, &a ) ) FAIL( "invalid plane list `%s'", *spec );
        b = a;
        if( *s == '-' && (s++, parse_int( &s, &b )) ) FAIL( "invalid plane list `%s'", *spec );
        if( a > b ) { int64_t t = a; a = b; b = t; }
        if( a < 0 || b >= X264_MVC_PLANES ) FAIL( "plane list `%s': planes are 0..%d", *spec, X264_MVC_PLANES - 1 );
        for( ; a <= b; a++ )
        {
            if( n == X264_MVC_PLANES ) FAIL( "plane list `%s' is too long", *spec );
            list[n++] = a;
        }
        if( *s != ',' ) break;
        s++;
    }
    if( *s && *s != ':' ) FAIL( "invalid plane list `%s'", *spec );
    *spec = s;
    return n;
}

static int parse_option( x264_mvc_planes_t *s, const char *arg, int force )
{
    int list[X264_MVC_PLANES], n, count = 0, depth[2];
    int64_t v[3];
    const char *c = arg;
    if( (n = parse_planes( &c, list )) < 0 ) return -1;
    while( *c == ':' && count < 3 )
    {
        c++;
        if( parse_int( &c, &v[count++] ) ) { count = 0; break; }
    }
    if( *c || (count != 1 && count != 3) )
        FAIL( "`%s' is neither PLANES:DEPTH nor PLANES:MIN:MAX:INTERVAL", arg );
    for( int i = 0; i < (count == 3 ? 2 : 1); i++ )
        if( check_depth( v[i], force, arg, &depth[i] ) ) return -1;
    if( count == 3 && depth[0] > depth[1] ) FAIL( "%s: the minimum depth is above the maximum", arg );
    if( count == 3 && (v[2] < 1 || v[2] > INT_MAX) ) FAIL( "%s: the interval must be 1 or more", arg );
    for( int i = 0; i < n; i++ )
        if( count == 1 ? set_fixed( s, list[i], depth[0], arg ) : set_sweep( s, list[i], depth[0], depth[1], v[2], arg ) )
            return -1;
    return 0;
}

/* JSON, read in place. js_skip() checks a value completely; everything else then
 * works on text that is known to be valid. */
static const char *js_space( const char *s )
{
    while( *s == ' ' || *s == '\t' || *s == '\n' || *s == '\r' ) s++;
    return s;
}

static const char *js_string( const char *s )
{
    if( *s++ != '"' ) return NULL;
    for( ; *s != '"'; s++ )
    {
        if( (uint8_t)*s < 0x20 ) return NULL;
        if( *s == '\\' && !*++s ) return NULL;
    }
    return s + 1;
}

static const char *js_skip( const char *s, int depth )
{
    s = js_space( s );
    if( *s == '"' ) return js_string( s );
    if( *s == '{' || *s == '[' )
    {
        char close = *s == '{' ? '}' : ']';
        if( depth >= MAX_NESTING ) return NULL;
        s = js_space( s + 1 );
        if( *s == close ) return s + 1;
        for( ;; s++ )
        {
            if( close == '}' )
            {
                if( !(s = js_string( js_space( s ) )) ) return NULL;
                s = js_space( s );
                if( *s++ != ':' ) return NULL;
            }
            if( !(s = js_skip( s, depth + 1 )) ) return NULL;
            s = js_space( s );
            if( *s == close ) return s + 1;
            if( *s != ',' ) return NULL;
        }
    }
    static const char *const word[] = { "true", "false", "null" };
    for( int i = 0; i < 3; i++ )
        if( !strncmp( s, word[i], strlen( word[i] ) ) ) return s + strlen( word[i] );
    if( *s == '-' ) s++;
    if( *s < '0' || *s > '9' ) return NULL;
    while( (*s >= '0' && *s <= '9') || *s == '.' || *s == 'e' || *s == 'E' || *s == '+' || *s == '-' ) s++;
    return s;
}

/* Next entry of an object or array: s is the container at first, then what this returned. */
static const char *js_next( const char *s, const char **key, const char **value )
{
    s = js_space( s );
    if( *s != '{' && *s != '[' && *s != ',' ) return NULL;
    s = js_space( s + 1 );
    if( *s == '}' || *s == ']' ) return NULL;
    if( key )
    {
        *key = s;
        s = js_space( js_string( s ) ) + 1;
    }
    *value = js_space( s );
    return js_space( js_skip( s, 0 ) );
}

static int js_is( const char *s, const char *text )
{
    size_t n = strlen( text );
    return *s == '"' && !strncmp( s + 1, text, n ) && s[n+1] == '"';
}

static const char *js_get( const char *object, const char *name )
{
    const char *key, *value, *s = object;
    if( *object != '{' ) return NULL;
    while( (s = js_next( s, &key, &value )) )
        if( js_is( key, name ) ) return value;
    return NULL;
}

static int js_count( const char *object )
{
    const char *key, *value, *s = object;
    int n = 0;
    while( (s = js_next( s, &key, &value )) ) n++;
    return n;
}

/* A whole number; anything else is an error. */
static int js_int( const char *s, int64_t *value )
{
    if( !s || (*s != '-' && (*s < '0' || *s > '9')) || parse_int( &s, value ) ) return -1;
    return *s && strchr( ",]} \t\r\n", *s ) ? 0 : -1;
}

static uint8_t *read_file( const char *path, size_t *size )
{
    FILE *f = x264_fopen( path, "rb" );
    uint8_t *data = NULL;
    size_t space = 0, n = 0;
    if( !f ) { fail( "cannot open `%s'", path ); return NULL; }
    for( ;; )
    {
        if( n == space )
        {
            uint8_t *more = realloc( data, (space = space ? 2 * space : 1 << 16) + 1 );
            if( !more ) break;
            data = more;
        }
        size_t got = fread( data + n, 1, space - n, f );
        n += got;
        if( !got )
        {
            if( ferror( f ) ) break;
            fclose( f );
            data[n] = 0;
            *size = n;
            return data;
        }
    }
    fclose( f );
    free( data );
    fail( "cannot read `%s'", path );
    return NULL;
}

static char *read_json( const char *path, const char **root )
{
    size_t size;
    char *text = (char *)read_file( path, &size );
    if( !text ) return NULL;
    const char *s = text, *end;
    if( size >= 3 && !memcmp( s, "\xef\xbb\xbf", 3 ) ) s += 3;
    end = js_skip( s, 0 );
    if( end && js_space( end ) == text + size )
    {
        *root = js_space( s );
        return text;
    }
    fail( "`%s' is not valid JSON", path );
    free( text );
    return NULL;
}

static int parse_job( x264_mvc_planes_t *s, const char *root, const char *path, int force )
{
    const char *entry, *it = root;
    int n = 0;
    if( *root != '[' ) FAIL( "batch job `%s': the top level must be an array", path );
    while( (it = js_next( it, NULL, &entry )) )
    {
        char what[64];
        int64_t plane, a, b = 0, interval = 0;
        int low, high = 0;
        const char *type = *entry == '{' ? js_get( entry, "type" ) : NULL;
        snprintf( what, sizeof(what), "batch job entry %d", ++n );
        int sweep = type && js_is( type, "sweep" );
        if( !type || (!sweep && !js_is( type, "static" )) ) FAIL( "%s: type must be static or sweep", what );
        if( js_count( entry ) != (sweep ? 5 : 3) || js_int( js_get( entry, "plane" ), &plane ) ||
            js_int( js_get( entry, sweep ? "min-depth" : "depth" ), &a ) ||
            (sweep && (js_int( js_get( entry, "max-depth" ), &b ) || js_int( js_get( entry, "interval" ), &interval ))) )
            FAIL( "%s must have exactly type, plane, %s", what, sweep ? "min-depth, max-depth, interval" : "depth" );
        if( check_depth( a, force, what, &low ) || (sweep && check_depth( b, force, what, &high )) ) return -1;
        if( sweep && (interval < 1 || interval > INT_MAX) ) FAIL( "%s: the interval must be 1 or more", what );
        if( sweep ? set_sweep( s, plane, low, high, interval, what ) : set_fixed( s, plane, low, what ) ) return -1;
    }
    return n ? 0 : fail( "batch job `%s' has no entries", path );
}

/* Imported planes, before they get their place. */
typedef struct
{
    uint8_t *data;
    int64_t frames;
    int id, rate;
} import_t;
typedef struct { import_t p[X264_MVC_PLANES]; int n; } imports_t;

static import_t *import_add( imports_t *set, int64_t id, int64_t frames, const char *path )
{
    if( id < 0 || id >= X264_MVC_PLANES ) { fail( "`%s': plane must be 0..%d", path, X264_MVC_PLANES - 1 ); return NULL; }
    if( set->n == X264_MVC_PLANES ) { fail( "`%s': more than %d planes", path, X264_MVC_PLANES ); return NULL; }
    import_t *p = &set->p[set->n];
    if( !(p->data = malloc( frames + 1 )) ) { fail( "out of memory" ); return NULL; }
    p->id = id;
    p->frames = frames;
    set->n++;
    return p;
}

static int import_ofs( imports_t *set, const char *path )
{
    static const uint8_t signature[8] = { 0x89, 'O', 'F', 'S', '\r', '\n', 0x1a, '\n' };
    size_t size, start = 41;
    uint8_t *d = read_file( path, &size );
    int error = -1;
    if( !d ) return -1;
    if( size < start || memcmp( d, signature, 8 ) )
        fail( "`%s' is not an OFS file", path );
    else
    {
        size_t frames = d[37] | d[38] << 8 | d[39] << 16 | (size_t)d[40] << 24;
        if( size != start + frames ) start += 8; /* the length again, 64 bits */
        if( size < start + frames )
            fail( "`%s' is shorter than its %" PRId64 " frames", path, (int64_t)frames );
        else
        {
            import_t *p = import_add( set, d[27], frames, path );
            if( p )
            {
                memcpy( p->data, d + start, frames );
                p->rate = d[28] >> 4;
                error = 0;
            }
        }
    }
    free( d );
    return error;
}

static int import_plane( imports_t *set, const char *root, const char *key, const char *plane, const char *path )
{
    const char *segments = js_get( plane, "segments" ), *segment, *it;
    int64_t id, frames = -1, end = 0, rate = 0, from, to, depth;
    if( js_int( js_get( plane, "plane_id" ), &id ) )
    {
        const char *k = key + 1;
        if( parse_int( &k, &id ) || *k != '"' ) FAIL( "`%s': an entry has no plane id", path );
    }
    if( !segments || *segments != '[' ) FAIL( "`%s': plane %d has no segments", path, (int)id );
    /* The segments must cover the plane without a gap. */
    for( it = segments; (it = js_next( it, NULL, &segment )); end = to + 1 )
        if( *segment != '{' || js_int( js_get( segment, "start_frame" ), &from ) || js_int( js_get( segment, "end_frame" ), &to ) ||
            js_int( js_get( segment, "depth" ), &depth ) || depth < -MAX_DEPTH || depth > MAX_DEPTH ||
            from != end || to < from || to >= INT_MAX )
            FAIL( "`%s': plane %d has a wrong segment at frame %d", path, (int)id, (int)end );
    if( js_int( js_get( plane, "num_frames" ), &frames ) || frames < 0 )
        if( js_int( js_get( root, "num_frames" ), &frames ) || frames < 0 )
            frames = end;
    if( frames != end ) FAIL( "`%s': the segments of plane %d cover %d of %d frames", path, (int)id, (int)end, (int)frames );
    if( js_int( js_get( plane, "frame_rate" ), &rate ) || rate < 1 )
        if( js_int( js_get( root, "frame_rate" ), &rate ) )
            rate = 0;
    import_t *p = import_add( set, id, frames, path );
    if( !p ) return -1;
    p->rate = rate;
    for( it = segments; (it = js_next( it, NULL, &segment )); )
    {
        js_int( js_get( segment, "start_frame" ), &from );
        js_int( js_get( segment, "end_frame" ), &to );
        js_int( js_get( segment, "depth" ), &depth );
        memset( p->data + from, depth_byte( depth ), to + 1 - from );
    }
    return 0;
}

static int import_json( imports_t *set, const char *path )
{
    const char *root, *key, *plane;
    char *text = read_json( path, &root );
    int error = -1;
    if( !text ) return -1;
    const char *format = js_get( root, "format" ), *it = js_get( root, "planes_details" );
    if( (format && *format == '"' && !js_is( format, "3dplaneforge-planes" )) || !it || *it != '{' )
        fail( "`%s' is not a plane JSON file", path );
    else
        for( error = 0; !error && (it = js_next( it, &key, &plane )); )
            error = import_plane( set, root, key, plane, path );
    free( text );
    return error;
}

/* One file, or the files 3D-Plane-00 to 3D-Plane-31 of a directory. */
static int import_path( imports_t *set, const char *path, const char *extension )
{
    int (*import)( imports_t *, const char * ) = strcmp( extension, "ofs" ) ? import_json : import_ofs;
    size_t length = strlen( path );
    x264_struct_stat st;
    while( length > 1 && (path[length-1] == '/' || path[length-1] == '\\') && path[length-2] != ':' ) length--;
    char *name = malloc( length + 32 );
    if( !name ) FAIL( "out of memory" );
    memcpy( name, path, length );
    name[length] = 0;
    int error = 0;
    if( x264_stat( name, &st ) || (st.st_mode & S_IFMT) != S_IFDIR )
        error = import( set, path );
    else
        for( int i = 0; i < X264_MVC_PLANES && !error; i++ )
        {
            sprintf( name + length, "/3D-Plane-%02d.%s", i, extension );
            if( !x264_stat( name, &st ) )
                error = import( set, name );
        }
    free( name );
    return error || set->n ? error : fail( "no 3D planes found in `%s'", path );
}

/* Give the imported planes their places and fit them to the length of the video. */
static int place_imports( x264_mvc_planes_t *s, imports_t *set, const x264_mvc_plane_opts_t *o,
                          int fill, int frame_rate, int64_t frames )
{
    int list[X264_MVC_PLANES], n = 0;
    if( o->target )
    {
        const char *t = o->target;
        if( (n = parse_planes( &t, list )) < 0 ) return -1;
        if( *t ) FAIL( "invalid plane list `%s'", o->target );
        if( n == 1 )
            for( ; n < set->n; n++ ) list[n] = list[0] + n;
        if( n != set->n ) FAIL( "--mvc-plane-target names %d planes, but %d were read", n, set->n );
    }
    for( int i = 0; i < set->n; i++ )
    {
        import_t *in = &set->p[i];
        int id = n ? list[i] : in->id;
        int64_t zeros = 0;
        if( claim( s, id, "import" ) ) return -1;
        plane_t *p = &s->p[id];
        for( int64_t k = 0; k < in->frames; k++ )
            zeros += !(in->data[k] & 127);
        if( zeros == in->frames )
            memset( in->data, EMPTY, in->frames ); /* an empty plane stays empty */
        else if( zeros )
        {
            if( !o->force )
                FAIL( "plane %d has %" PRId64 " pictures with depth 0, which marks an empty plane (--mvc-plane-force writes +1)", id, zeros );
            for( int64_t k = 0; k < in->frames; k++ )
                if( !(in->data[k] & 127) ) in->data[k] = 1;
        }
        if( in->rate && frame_rate && in->rate != frame_rate )
            fprintf( stderr, "x264 MVC [warning]: 3D plane %d was made for frame rate code %d, the video has %d\n", id, in->rate, frame_rate );
        if( frames && in->frames != frames )
        {
            if( !o->fill )
                FAIL( "plane %d has %" PRId64 " pictures, the video %" PRId64 " (--mvc-plane-fill DEPTH resolves this)", id, in->frames, frames );
            fprintf( stderr, "x264 MVC [warning]: 3D plane %d has %" PRId64 " pictures, the video %" PRId64 "; %s get depth %d\n", id,
                     in->frames, frames, in->frames < frames ? "the others" : "all", fill );
        }
        if( o->fill ) p->fill = depth_byte( fill );
        p->given = in->frames;
        if( frames && in->frames > frames ) continue; /* as 3DPlaneForge: does not belong to this video */
        p->data = in->data;
        p->size = p->space = in->frames;
        in->data = NULL;
    }
    return 0;
}

x264_mvc_planes_t *x264_mvc_planes_open( const x264_mvc_plane_opts_t *o, int frame_rate, int64_t frames )
{
    x264_mvc_planes_t *s = calloc( 1, sizeof(*s) );
    imports_t set = {0};
    int error = !s, fill = 0;
    if( error ) fail( "out of memory" );
    else if( o->json && o->ofs ) error = fail( "--mvc-plane-json and --mvc-plane-ofs exclude each other" );
    else if( (o->target || o->fill) && !o->json && !o->ofs )
        error = fail( "--mvc-plane-target and --mvc-plane-fill need --mvc-plane-json or --mvc-plane-ofs" );
    if( !error && o->fill )
    {
        const char *f = o->fill;
        int64_t depth;
        if( parse_int( &f, &depth ) || *f ) error = fail( "invalid depth `%s'", o->fill );
        else error = check_depth( depth, o->force, "--mvc-plane-fill", &fill );
    }
    if( !error && o->job )
    {
        const char *root;
        char *text = read_json( o->job, &root );
        error = !text || parse_job( s, root, o->job, o->force );
        free( text );
    }
    if( !error && (o->json || o->ofs) )
        error = import_path( &set, o->json ? o->json : o->ofs, o->json ? "json" : "ofs" ) ||
                place_imports( s, &set, o, fill, frame_rate, frames );
    for( int i = 0; i < o->count && !error; i++ )
        error = parse_option( s, o->plane[i], o->force );
    for( int i = 0; i < set.n; i++ )
        free( set.p[i].data );
    if( error )
    {
        x264_mvc_planes_close( s );
        return NULL;
    }
    int used = 0;
    s->frames = frames;
    for( int i = 0; i < X264_MVC_PLANES; i++ ) used += s->p[i].used;
    fprintf( stderr, "x264 MVC: depths for %d of %d 3D planes\n", used, X264_MVC_PLANES );
    return s;
}

int x264_mvc_planes_read( x264_mvc_planes_t *s, int plane, int64_t first, int count, uint8_t *dst )
{
    plane_t *p = &s->p[plane];
    if( !p->used )
    {
        memset( dst, EMPTY, count );
        return 0;
    }
    while( p->interval && p->size < first + count )
    {
        if( p->size == p->space )
        {
            uint8_t *more = realloc( p->data, p->space ? 2 * p->space : 4096 );
            if( !more ) FAIL( "out of memory" );
            p->data = more;
            p->space = p->space ? 2 * p->space : 4096;
        }
        p->data[p->size++] = sweep_next( p );
    }
    for( int i = 0; i < count; i++ )
        dst[i] = first + i < p->size ? p->data[first + i] : p->fill;
    return 0;
}

void x264_mvc_planes_finish( const x264_mvc_planes_t *s, int64_t frames )
{
    if( !s || s->frames == frames ) return; /* checked before */
    for( int i = 0; i < X264_MVC_PLANES; i++ )
    {
        const plane_t *p = &s->p[i];
        if( p->used && p->given >= 0 && p->given != frames && (p->data || !p->given) )
            fprintf( stderr, "x264 MVC [warning]: 3D plane %d had %" PRId64 " pictures, the video %" PRId64 "; %s\n", i, p->given, frames,
                     p->given > frames ? "the rest was not used" : p->fill == EMPTY ? "the end is empty" : "the end has the fill depth" );
    }
}

void x264_mvc_planes_close( x264_mvc_planes_t *s )
{
    for( int i = 0; s && i < X264_MVC_PLANES; i++ )
        free( s->p[i].data );
    free( s );
}
