#pragma once
/* engine-free, gate: tools/pf_map_test.cpp ( tools/pf_map_check.py ). planes = GetBrushInfo: solid where dot( n, p ) < d */
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace n_pm
{
	struct plane_t {
		float nx, ny, nz, d;
	};

	/* one wall face's top edge: n = unit xy out of the brush, a..b on the wall at z */
	struct seam_t {
		float nx = 0.f, ny = 0.f;
		float z  = 0.f;
		float ax = 0.f, ay = 0.f;
		float bx = 0.f, by = 0.f;
		/* face moves INTO the brush per unit up ( nz / |n.xy| ): 0 plumb, > 0 leans back, < 0 overhang. wall-above ray follows it */
		float lean = 0.f;
		float len( ) const
		{
			const float dx = bx - ax, dy = by - ay;
			return std::sqrt( dx * dx + dy * dy );
		}
	};

	/* the crosshair finder's own bound. was 0.2: the edge is the face cut by the FLAT top, so it is level whatever the face
	   does below it, and 0.2 threw away every leaning wall / overhang. past 0.7 = floor, its edge is a ledge */
	constexpr float k_max_nz  = 0.7f;
	constexpr float k_min_len = 12.f;
	constexpr float k_max_len = 8192.f;

	/* lowest up plane = the real top ( bevels duplicate it ); none = wedge / ramp */
	inline bool brush_top( const plane_t* p, int count, float& z_top )
	{
		bool found = false;
		for ( int i = 0; i < count; ++i ) {
			if ( p[ i ].nz < 0.999f )
				continue;
			const float z = p[ i ].d / p[ i ].nz;
			if ( !found || z < z_top ) {
				z_top = z;
				found = true;
			}
		}
		return found;
	}

	inline bool face_seam( const plane_t* p, int count, int face, float z_top, seam_t& out )
	{
		if ( face < 0 || face >= count )
			return false;
		const plane_t& w = p[ face ];
		if ( std::fabs( w.nz ) > k_max_nz )
			return false;
		const float len2 = std::sqrt( w.nx * w.nx + w.ny * w.ny );
		if ( len2 < 0.1f )
			return false;

		const float nx = w.nx / len2, ny = w.ny / len2;
		const float d2 = ( w.d - w.nz * z_top ) / len2;
		const float px = nx * d2, py = ny * d2;
		const float tx = ny, ty = -nx;

		float smin = -k_max_len, smax = k_max_len;
		for ( int i = 0; i < count; ++i ) {
			if ( i == face )
				continue;
			const float a = p[ i ].nx * tx + p[ i ].ny * ty;
			const float c = p[ i ].d - p[ i ].nz * z_top - ( p[ i ].nx * px + p[ i ].ny * py );
			if ( a > 1e-4f ) {
				const float s = c / a;
				if ( s < smax )
					smax = s;
			} else if ( a < -1e-4f ) {
				const float s = c / a;
				if ( s > smin )
					smin = s;
			} else if ( c < -1e-3f )
				return false;
			if ( smax - smin < k_min_len )
				return false;
		}
		if ( smax - smin < k_min_len || smax - smin > k_max_len )
			return false;

		out.nx = nx;
		out.ny = ny;
		out.z    = z_top;
		out.lean = w.nz / len2;
		out.ax   = px + tx * smin;
		out.ay = py + ty * smin;
		out.bx = px + tx * smax;
		out.by = py + ty * smax;
		return true;
	}

	/* appends, never clears */
	inline void brush_seams( const plane_t* p, int count, std::vector< seam_t >& out )
	{
		float z_top = 0.f;
		if ( !brush_top( p, count, z_top ) )
			return;
		seam_t s;
		for ( int i = 0; i < count; ++i )
			if ( face_seam( p, count, i, z_top, s ) )
				out.push_back( s );
	}

	/* a row of brushes = one seam. depth 0.5u tolerant, height 1/64u: the probe owns the 1u unit z falls in */
	inline void merge( std::vector< seam_t >& v, float gap = 2.f )
	{
		auto key = []( const seam_t& s ) {
			const float d = s.nx * s.ax + s.ny * s.ay;
			/* lean too: same edge line, different wall above it ( plumb vs leaning ) = two runs */
			return std::array< long, 5 >{ std::lround( s.nx * 100.f ), std::lround( s.ny * 100.f ), std::lround( d * 2.f ), std::lround( s.z * 64.f ),
				                          std::lround( s.lean * 100.f ) };
		};
		auto proj = []( const seam_t& s, float x, float y ) { return s.ny * x - s.nx * y; };

		std::sort( v.begin( ), v.end( ), [ & ]( const seam_t& a, const seam_t& b ) {
			const auto ka = key( a ), kb = key( b );
			if ( ka != kb )
				return ka < kb;
			return ( std::min )( proj( a, a.ax, a.ay ), proj( a, a.bx, a.by ) ) < ( std::min )( proj( b, b.ax, b.ay ), proj( b, b.bx, b.by ) );
		} );

		std::vector< seam_t > outv;
		for ( const seam_t& s : v ) {
			if ( !outv.empty( ) && key( outv.back( ) ) == key( s ) ) {
				seam_t& m      = outv.back( );
				const float m0 = proj( m, m.ax, m.ay ), m1 = proj( m, m.bx, m.by );
				const float s0 = proj( m, s.ax, s.ay ), s1 = proj( m, s.bx, s.by );
				const float mlo = ( std::min )( m0, m1 ), mhi = ( std::max )( m0, m1 );
				const float slo = ( std::min )( s0, s1 ), shi = ( std::max )( s0, s1 );
				if ( slo <= mhi + gap && shi >= mlo - gap ) {
					if ( slo < mlo ) {
						m.ax = ( s0 < s1 ) ? s.ax : s.bx;
						m.ay = ( s0 < s1 ) ? s.ay : s.by;
					}
					if ( shi > mhi ) {
						m.bx = ( s0 < s1 ) ? s.bx : s.ax;
						m.by = ( s0 < s1 ) ? s.by : s.ay;
					}
					continue;
				}
			}
			outv.push_back( s );
		}
		v.swap( outv );
	}

	/* no gap between samples wider than stride, ends inset */
	inline int sample_count( float len, float stride, int cap )
	{
		if ( len < k_min_len )
			return 0;
		const float usable = len - 2.f * ( std::min )( 8.f, len * 0.25f );
		const float step   = ( std::max )( stride, 1.f );
		int n              = 1 + static_cast< int >( std::floor( usable / step ) );
		if ( n > 1 && usable / static_cast< float >( n - 1 ) > step )
			n++;
		return n < 1 ? 1 : ( n > cap ? cap : n );
	}

	inline float sample_t( int i, int n, float len )
	{
		if ( n <= 1 )
			return 0.5f;
		const float inset = ( std::min )( 8.f, len * 0.25f ) / ( std::max )( len, 1e-3f );
		return inset + ( 1.f - 2.f * inset ) * ( static_cast< float >( i ) / static_cast< float >( n - 1 ) );
	}

	/* hit at t_in, miss at t_out: bisect, return the middle of the last bracket ( run end within stride / 2^(steps+1) ) */
	template < class F >
	inline float refine_edge( float t_in, float t_out, int steps, F&& hit )
	{
		for ( int i = 0; i < steps; ++i ) {
			const float m = 0.5f * ( t_in + t_out );
			( hit( m ) ? t_in : t_out ) = m;
		}
		return 0.5f * ( t_in + t_out );
	}

	/* squared xy distance point -> seam segment ( scan order: nearest seams first ) */
	inline float dist2( const seam_t& s, float x, float y )
	{
		const float dx = s.bx - s.ax, dy = s.by - s.ay;
		const float l2 = dx * dx + dy * dy;
		float t        = l2 > 1e-6f ? ( ( x - s.ax ) * dx + ( y - s.ay ) * dy ) / l2 : 0.f;
		t              = t < 0.f ? 0.f : ( t > 1.f ? 1.f : t );
		const float ex = s.ax + dx * t - x, ey = s.ay + dy * t - y;
		return ex * ex + ey * ey;
	}

	/* ---- edge glide lines: slanted faces les_surf.cpp rides ( k_surf_nz_min / max there ) ---- */
	constexpr float k_glide_nz_min = 0.2f, k_glide_nz_max = 0.7f;
	constexpr float k_glide_min_rise = 4.f, k_glide_show = 2.f; /* 1u lets 2 floors through, 3u loses real spots */
	constexpr float k_glide_min_len  = 48.f; /* 32u stubs: solver catches 1 fall in 3, ride over in 0.2 s */

	inline float seam_nz( const seam_t& s ) { return s.lean / std::sqrt( 1.f + s.lean * s.lean ); }

	/* level top edge of one slanted face: the face cut out of its plane by every other side. x = level, y = up the slope */
	inline bool slope_lip( const plane_t* p, int count, int face, seam_t& out )
	{
		if ( face < 0 || face >= count )
			return false;
		const plane_t& w = p[ face ];
		if ( !( w.nz > k_glide_nz_min && w.nz < k_glide_nz_max ) )
			return false;
		struct pt_t {
			double x, y;
		};
		const double nh = std::sqrt( double( w.nx ) * w.nx + double( w.ny ) * w.ny );
		const double ux = w.ny / nh, uy = -w.nx / nh; /* a -> b the way merge( ) wants */
		const double vx = -w.nx * w.nz / nh, vy = -w.ny * w.nz / nh, vz = nh;
		const double cx = double( w.nx ) * w.d, cy = double( w.ny ) * w.d, cz = double( w.nz ) * w.d;
		constexpr double k_far = 100000.0;
		std::vector< pt_t > poly{ { -k_far, -k_far }, { k_far, -k_far }, { k_far, k_far }, { -k_far, k_far } }, cut;
		for ( int i = 0; i < count && poly.size( ) >= 3; ++i ) {
			const plane_t& m = p[ i ];
			const double a = m.nx * ux + m.ny * uy, b = m.nx * vx + m.ny * vy + m.nz * vz;
			if ( i == face || std::fabs( a ) + std::fabs( b ) < 1e-5 )
				continue;
			const double c = m.nx * cx + m.ny * cy + m.nz * cz - m.d;
			cut.clear( );
			for ( size_t k = 0; k < poly.size( ); ++k ) {
				const pt_t &q = poly[ k ], &r = poly[ ( k + 1 ) % poly.size( ) ];
				const double dq = c + a * q.x + b * q.y, dr = c + a * r.x + b * r.y;
				if ( dq <= 1e-3 )
					cut.push_back( q );
				if ( ( dq <= 1e-3 ) != ( dr <= 1e-3 ) ) {
					const double t = ( dq - 1e-3 ) / ( dq - dr );
					cut.push_back( { q.x + t * ( r.x - q.x ), q.y + t * ( r.y - q.y ) } );
				}
			}
			poly.swap( cut );
		}
		if ( poly.size( ) < 3 )
			return false;
		double lo = poly[ 0 ].y, hi = lo;
		for ( const pt_t& q : poly ) {
			lo = ( std::min )( lo, q.y );
			hi = ( std::max )( hi, q.y );
		}
		double s0 = 1e9, s1 = -1e9;
		for ( const pt_t& q : poly )
			if ( ( hi - q.y ) * vz < 0.05 ) {
				s0 = ( std::min )( s0, q.x );
				s1 = ( std::max )( s1, q.x );
			}
		if ( ( hi - lo ) * vz < k_glide_min_rise || s1 - s0 < k_min_len || s1 - s0 > k_max_len )
			return false;
		const double px = cx + vx * hi, py = cy + vy * hi;
		out.nx   = static_cast< float >( w.nx / nh );
		out.ny   = static_cast< float >( w.ny / nh );
		out.lean = static_cast< float >( w.nz / nh );
		out.z    = static_cast< float >( cz + vz * hi );
		out.ax   = static_cast< float >( px + ux * s0 );
		out.ay   = static_cast< float >( py + uy * s0 );
		out.bx   = static_cast< float >( px + ux * s1 );
		out.by   = static_cast< float >( py + uy * s1 );
		return true;
	}

	/* stretches of 0..len where open( s ) holds, ends bisected */
	template < class F, class E >
	inline void open_runs( float len, float step, float min_len, F&& open, E&& emit )
	{
		float from = -1.f, last = 0.f;
		for ( float s = 0.f;; s = ( std::min )( s + step, len ) ) {
			const bool ok = open( s );
			if ( ok && from < 0.f )
				from = s <= 0.f ? 0.f : refine_edge( s, last, 6, open );
			else if ( !ok && from >= 0.f ) {
				const float e = refine_edge( last, s, 6, open );
				if ( e - from >= min_len )
					emit( from, e );
				from = -1.f;
			}
			last = s;
			if ( s >= len )
				break;
		}
		if ( from >= 0.f && len - from >= min_len )
			emit( from, len );
	}

	/* drop( x, y, z_hi, z_lo, nx, ny, nz ): does a ducked hull let down there land on this very face. hull is 32 wide.
	   asked at the lip and k_glide_show down the slope: less showing over a floor = you land on the floor */
	template < class D, class E >
	inline void glide_runs( const seam_t& s, D&& drop, E&& emit )
	{
		const float len = s.len( ), nz = seam_nz( s ), nh = std::sqrt( 1.f - nz * nz );
		if ( len < k_glide_min_len )
			return;
		const float out = 16.f * ( std::fabs( s.nx ) + std::fabs( s.ny ) ) + 0.3f;
		const float tx = ( s.bx - s.ax ) / len, ty = ( s.by - s.ay ) / len;
		open_runs(
			len, 8.f, k_glide_min_len,
			[ & ]( float a ) {
				const auto at = [ & ]( float o ) { return drop( s.ax + tx * a + s.nx * o, s.ay + ty * a + s.ny * o, s.z + 20.f, s.z - 12.f, s.nx * nh, s.ny * nh, nz ); };
				return at( out ) && at( out + k_glide_show * s.lean );
			},
			[ & ]( float a, float b ) { emit( a / len, b / len ); } );
	}
}
