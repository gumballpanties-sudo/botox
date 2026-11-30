#pragma once

#include <algorithm>
#include <cmath>
#include "../../dependencies/imgui/imgui.h"
#include "../../dependencies/imgui/imgui_internal.h"

/* soul death particle shapes ( kill_effects k_kfx_ps kind 4..12 ), shared with detection particles. index = combo, 0 = circle.
   outline( ) = same shapes as the shader sdf, checked by tools/soul_shape_check.py */
namespace n_particle_shape
{
	inline constexpr const char* k_names = "circle\0" "4 star\0" "5 star\0" "triangle\0" "square\0" "cross\0" "butterfly\0" "snowflake\0" "heart\0" "flower\0";
	inline constexpr int k_last          = 9;
	inline constexpr float k_scale       = 1.6f; // shape tip radius per circle radius
	inline constexpr int k_max_points    = 66;

	// == k_kfx_ps k_bfly: right half, bottom notch -> top notch
	inline constexpr float k_bfly[ 26 ][ 2 ] = {
		{ 0.0000f, -0.4267f }, { 0.0145f, -0.5783f }, { 0.0548f, -0.7177f }, { 0.1164f, -0.8324f }, { 0.1944f, -0.9103f }, { 0.2843f, -0.9390f },
		{ 0.3950f, -0.9165f }, { 0.4854f, -0.8552f }, { 0.5463f, -0.7643f }, { 0.5686f, -0.6530f }, { 0.5431f, -0.5356f }, { 0.4747f, -0.4412f },
		{ 0.6261f, -0.3698f }, { 0.7462f, -0.2555f }, { 0.8253f, -0.1079f }, { 0.8538f, 0.0634f }, { 0.8538f, 0.4450f }, { 0.8215f, 0.5652f },
		{ 0.7364f, 0.6507f }, { 0.6164f, 0.6832f }, { 0.5839f, 0.6801f }, { 0.4987f, 0.6585f }, { 0.3793f, 0.5997f }, { 0.2441f, 0.4854f },
		{ 0.1115f, 0.2968f }, { 0.0000f, 0.0155f } };

	// == k_kfx_ps k_snow[ 2.. ]: top arm right half, tip corner -> branch root -> branch tips -> branch root -> 30 deg bisector
	inline constexpr float k_snow[ 6 ][ 2 ] = {
		{ 0.0993f, 0.9931f }, { 0.0936f, 0.7641f }, { 0.3016f, 0.9275f }, { 0.3936f, 0.8104f }, { 0.0887f, 0.5708f }, { 0.0779f, 0.1348f } };

	// == k_kfx_ps k_heart: right half, bottom tip -> top notch
	inline constexpr float k_heart[ 15 ][ 2 ] = {
		{ 0.0000f, -0.9980f }, { 0.1370f, -0.8733f }, { 0.4078f, -0.6248f }, { 0.6314f, -0.4019f }, { 0.8004f, -0.1943f }, { 0.9073f, 0.0082f },
		{ 0.9446f, 0.2158f }, { 0.9185f, 0.3820f }, { 0.8455f, 0.5248f }, { 0.7336f, 0.6366f }, { 0.5908f, 0.7094f }, { 0.4251f, 0.7354f },
		{ 0.2647f, 0.7111f }, { 0.1194f, 0.6432f }, { 0.0000f, 0.5389f } };

	// == k_kfx_ps k_flower: right half, bottom notch -> petals -> top petal tip. origin = hole center
	inline constexpr float k_flower[ 24 ][ 2 ] = {
		{ 0.0000f, -0.6081f }, { 0.0774f, -0.7493f }, { 0.2033f, -0.8443f }, { 0.3603f, -0.8799f }, { 0.5180f, -0.8471f }, { 0.6456f, -0.7544f },
		{ 0.7256f, -0.6146f }, { 0.7402f, -0.4542f }, { 0.6888f, -0.3051f }, { 0.5784f, -0.1879f }, { 0.7366f, -0.1580f }, { 0.8658f, -0.0676f },
		{ 0.9482f, 0.0708f }, { 0.9658f, 0.2308f }, { 0.9171f, 0.3808f }, { 0.8088f, 0.5000f }, { 0.6608f, 0.5636f }, { 0.5031f, 0.5607f },
		{ 0.3575f, 0.4919f }, { 0.3779f, 0.6517f }, { 0.3319f, 0.8025f }, { 0.2257f, 0.9236f }, { 0.1175f, 0.9795f }, { 0.0000f, 0.9981f } };

	// round hole at 0, 0 ( unit radius, 0 = none ): fill_screen draws a ring instead of the center fan
	inline float hole( const int shape )
	{
		return shape == 9 ? 0.2495f : 0.f;
	}

	/* points off the center fan: snowflake branch tips ( 11 per arm, L4 L3 / R3 R4 ). a run of them fans from the point
	   before it ( a convex branch quad ), so the flake fills though it is not star shaped from 0, 0 */
	inline bool ear( const int shape, const int i )
	{
		const int k = i % 11;
		return shape == 7 && ( k == 1 || k == 2 || k == 7 || k == 8 );
	}

	/* unit outline, tips at r 1, +y up, clockwise ( imgui winding once y flips to screen ), star shaped from 0, 0 but for ear( ) points.
	   last point never an ear */
	inline int outline( const int shape, float ( &out )[ k_max_points ][ 2 ] )
	{
		int n          = 0;
		const auto put = [ & ]( const float x, const float y ) {
			out[ n ][ 0 ] = x;
			out[ n ][ 1 ] = y;
			++n;
		};

		if ( shape >= 1 && shape <= 4 ) {
			// shader fold: tip, notch at rf, tip ... ( rf = cos( pi / tips ) is the plain polygon )
			constexpr int k_tips[ 4 ]    = { 4, 5, 3, 4 };
			constexpr float k_notch[ 4 ] = { 0.431f, 0.454f, 0.5f, 0.7071068f };
			const int tips               = k_tips[ shape - 1 ];
			for ( int k = 0; k < tips * 2; ++k ) {
				const float a = 3.14159265f * static_cast< float >( k ) / static_cast< float >( tips );
				const float r = k & 1 ? k_notch[ shape - 1 ] : 1.f;
				put( r * std::sin( a ), r * std::cos( a ) );
			}
		} else if ( shape == 5 ) {
			constexpr float w = 0.23f, l = 0.973f;
			constexpr float k_cross[ 12 ][ 2 ] = { { -w, l }, { w, l }, { w, w }, { l, w }, { l, -w }, { w, -w }, { w, -l }, { -w, -l }, { -w, -w }, { -l, -w }, { -l, w }, { -w, w } };
			for ( const auto& p : k_cross )
				put( p[ 0 ], p[ 1 ] );
		} else if ( shape == 6 ) {
			for ( int i = 25; i >= 0; --i )
				put( k_bfly[ i ][ 0 ], k_bfly[ i ][ 1 ] );
			for ( int i = 1; i <= 24; ++i )
				put( -k_bfly[ i ][ 0 ], k_bfly[ i ][ 1 ] );
		} else if ( shape == 7 ) {
			// 6 arms clockwise from +y: mirrored half reversed ( L5 .. L1 ), half ( R1 .. R6 ); R6 on the bisector = next arm's L6
			for ( int arm = 0; arm < 6; ++arm ) {
				const float sn = std::sin( 1.0471976f * static_cast< float >( arm ) ), cs = std::cos( 1.0471976f * static_cast< float >( arm ) );
				const auto rot = [ & ]( const float x, const float y ) { put( x * cs + y * sn, y * cs - x * sn ); };
				for ( int i = 4; i >= 0; --i )
					rot( -k_snow[ i ][ 0 ], k_snow[ i ][ 1 ] );
				for ( int i = 0; i <= 5; ++i )
					rot( k_snow[ i ][ 0 ], k_snow[ i ][ 1 ] );
			}
		} else if ( shape == 8 ) {
			for ( int i = 14; i >= 0; --i )
				put( k_heart[ i ][ 0 ], k_heart[ i ][ 1 ] );
			for ( int i = 1; i <= 13; ++i )
				put( -k_heart[ i ][ 0 ], k_heart[ i ][ 1 ] );
		} else if ( shape == 9 ) {
			for ( int i = 23; i >= 0; --i )
				put( k_flower[ i ][ 0 ], k_flower[ i ][ 1 ] );
			for ( int i = 1; i <= 22; ++i )
				put( -k_flower[ i ][ 0 ], k_flower[ i ][ 1 ] );
		}
		return n;
	}

	/* per point outward miter ( edge normals averaged, length 1 / cos keeps the fringe width at corners, capped 10x ).
	   any winding: the area sign turns it outward ( a 3d plane seen from behind flips it ) */
	inline void miters( const ImVec2* pts, const int n, ImVec2* out )
	{
		float area = 0.f;
		for ( int i = 0; i < n; ++i )
			area += pts[ i ].x * pts[ ( i + 1 ) % n ].y - pts[ ( i + 1 ) % n ].x * pts[ i ].y;
		const float side = area < 0.f ? -1.f : 1.f;

		ImVec2 nrm[ k_max_points ];
		for ( int i = 0; i < n; ++i ) {
			const ImVec2& a = pts[ i ];
			const ImVec2& b = pts[ ( i + 1 ) % n ];
			const float len = std::sqrt( ( b.x - a.x ) * ( b.x - a.x ) + ( b.y - a.y ) * ( b.y - a.y ) );
			nrm[ i ]        = len > 0.f ? ImVec2( side * ( b.y - a.y ) / len, side * ( a.x - b.x ) / len ) : ImVec2( 0.f, 0.f );
		}
		for ( int i0 = n - 1, i1 = 0; i1 < n; i0 = i1++ ) {
			float mx = ( nrm[ i0 ].x + nrm[ i1 ].x ) * 0.5f, my = ( nrm[ i0 ].y + nrm[ i1 ].y ) * 0.5f;
			if ( const float d2 = mx * mx + my * my; d2 > 1e-6f ) {
				const float inv = ( std::min )( 1.f / d2, 100.f );
				mx *= inv;
				my *= inv;
			}
			out[ i1 ] = ImVec2( mx, my );
		}
	}

	/* hole( shape ) > 0: ring between the outline and the hole, both with fringe. outline star shaped from center, hole point i =
	   screen lerp center -> point i by rh / |unit i| ( exact in 2d; on a 3d plane perspective bends the hole a hair ).
	   verts 2i / 2i + 1 = outline point i ( like the fan ), 2n + 2i / 2n + 2i + 1 = hole point i, no center vertex */
	inline void fill_ring( ImDrawList* dl, const ImVec2& center, const ImVec2* pts, const int n, const ImU32 col, const int shape, const float rh )
	{
		float unit[ k_max_points ][ 2 ];
		if ( outline( shape, unit ) != n )
			return;

		ImVec2 in[ k_max_points ], mo[ k_max_points ], mi[ k_max_points ];
		for ( int i = 0; i < n; ++i ) {
			const float t = rh / std::sqrt( unit[ i ][ 0 ] * unit[ i ][ 0 ] + unit[ i ][ 1 ] * unit[ i ][ 1 ] );
			in[ i ]       = ImVec2( center.x + ( pts[ i ].x - center.x ) * t, center.y + ( pts[ i ].y - center.y ) * t );
		}
		miters( pts, n, mo );
		miters( in, n, mi );

		const ImVec2 uv   = dl->_Data->TexUvWhitePixel;
		const float half  = dl->_FringeScale * 0.5f;
		const ImU32 clear = col & ~IM_COL32_A_MASK;
		dl->PrimReserve( n * 18, n * 4 );
		const unsigned int base = dl->_VtxCurrentIdx;
		const unsigned int ring = base + static_cast< unsigned int >( n ) * 2u;
		for ( int i = 0; i < n; ++i ) {
			dl->PrimWriteVtx( ImVec2( pts[ i ].x - mo[ i ].x * half, pts[ i ].y - mo[ i ].y * half ), uv, col );
			dl->PrimWriteVtx( ImVec2( pts[ i ].x + mo[ i ].x * half, pts[ i ].y + mo[ i ].y * half ), uv, clear );
		}
		// hole fringe fades toward the center ( the hole polygon's outward miter points into the body )
		for ( int i = 0; i < n; ++i ) {
			dl->PrimWriteVtx( ImVec2( in[ i ].x + mi[ i ].x * half, in[ i ].y + mi[ i ].y * half ), uv, col );
			dl->PrimWriteVtx( ImVec2( in[ i ].x - mi[ i ].x * half, in[ i ].y - mi[ i ].y * half ), uv, clear );
		}
		const auto tri = [ & ]( const unsigned int a, const unsigned int b, const unsigned int c ) {
			dl->PrimWriteIdx( static_cast< ImDrawIdx >( a ) );
			dl->PrimWriteIdx( static_cast< ImDrawIdx >( b ) );
			dl->PrimWriteIdx( static_cast< ImDrawIdx >( c ) );
		};
		for ( int i0 = n - 1, i1 = 0; i1 < n; i0 = i1++ ) {
			const unsigned int o0 = base + static_cast< unsigned int >( i0 ) * 2u, o1 = base + static_cast< unsigned int >( i1 ) * 2u;
			const unsigned int h0 = ring + static_cast< unsigned int >( i0 ) * 2u, h1 = ring + static_cast< unsigned int >( i1 ) * 2u;
			tri( o0, o1, h1 );
			tri( h1, h0, o0 );
			tri( o1, o0, o0 + 1u );
			tri( o0 + 1u, o1 + 1u, o1 );
			tri( h1, h0, h0 + 1u );
			tri( h0 + 1u, h1 + 1u, h1 );
		}
	}

	/* imgui AddConvexPolyFilled fringe over screen points, fanned from center ( stars / cross / butterfly are concave,
	   star shaped from center ), ear( shape ) points fanned from the point before their run, hole( shape ) = ring.
	   any winding: the area sign turns the fringe outward ( a 3d plane seen from behind flips it ) */
	inline void fill_screen( ImDrawList* dl, const ImVec2& center, const ImVec2* pts, const int n, const ImU32 col, const int shape = 0 )
	{
		if ( n < 3 || n > k_max_points )
			return;
		if ( const float rh = hole( shape ); rh > 0.f ) {
			fill_ring( dl, center, pts, n, col, shape, rh );
			return;
		}

		ImVec2 m[ k_max_points ];
		miters( pts, n, m );

		const ImVec2 uv   = dl->_Data->TexUvWhitePixel;
		const float half  = dl->_FringeScale * 0.5f;
		const ImU32 clear = col & ~IM_COL32_A_MASK;
		dl->PrimReserve( n * 9, n * 2 + 1 );
		const unsigned int base = dl->_VtxCurrentIdx;
		const unsigned int mid  = base + static_cast< unsigned int >( n ) * 2u;
		// one fill triangle per edge either way: an ear edge's ( hub, in0, in1 ) + a fan edge's ( mid, hub, in1 ) = ears + fans = n
		unsigned int hub = base + static_cast< unsigned int >( n - 1 ) * 2u;
		for ( int i0 = n - 1, i1 = 0; i1 < n; i0 = i1++ ) {
			dl->PrimWriteVtx( ImVec2( pts[ i1 ].x - m[ i1 ].x * half, pts[ i1 ].y - m[ i1 ].y * half ), uv, col );
			dl->PrimWriteVtx( ImVec2( pts[ i1 ].x + m[ i1 ].x * half, pts[ i1 ].y + m[ i1 ].y * half ), uv, clear );

			const unsigned int in0 = base + static_cast< unsigned int >( i0 ) * 2u, in1 = base + static_cast< unsigned int >( i1 ) * 2u;
			const auto tri = [ & ]( const unsigned int a, const unsigned int b, const unsigned int c ) {
				dl->PrimWriteIdx( static_cast< ImDrawIdx >( a ) );
				dl->PrimWriteIdx( static_cast< ImDrawIdx >( b ) );
				dl->PrimWriteIdx( static_cast< ImDrawIdx >( c ) );
			};
			if ( ear( shape, i0 ) )
				tri( hub, in0, in1 );
			if ( !ear( shape, i1 ) ) {
				tri( mid, hub, in1 );
				hub = in1;
			}
			tri( in1, in0, in0 + 1u );
			tri( in0 + 1u, in1 + 1u, in1 );
		}
		dl->PrimWriteVtx( center, uv, col );
	}

	/* 2d glyph: outline at radius, spin 0..1 */
	inline void fill( ImDrawList* dl, const ImVec2& center, const float radius, const float spin, const ImU32 col, const int shape )
	{
		float unit[ k_max_points ][ 2 ];
		const int n = outline( shape, unit );
		if ( n < 3 )
			return;

		const float sn = std::sin( spin * 6.2831853f ), cs = std::cos( spin * 6.2831853f );
		ImVec2 pts[ k_max_points ];
		for ( int i = 0; i < n; ++i )
			pts[ i ] = ImVec2( center.x + ( unit[ i ][ 0 ] * cs - unit[ i ][ 1 ] * sn ) * radius,
			                   center.y - ( unit[ i ][ 0 ] * sn + unit[ i ][ 1 ] * cs ) * radius );
		fill_screen( dl, center, pts, n, col, shape );
	}

	/* 3d planar rotation ( clipart "3d rotation" ), float[ 3 ] so every game's vector type can use it.
	   tumble = rodrigues about unit axis k from the unit start frame u0 / v0. w 1 = tumbling, 0 = flat on the unit landing
	   normal n with the in-plane turn the tumble had at angle_land, so the blend over the settle has no pop.
	   out u / v orthonormal ( checked by tools/tumble_frame_test.cpp ) */
	inline void rotate3( const float* p, const float* k, const float c, const float s, float* out )
	{
		const float kp = k[ 0 ] * p[ 0 ] + k[ 1 ] * p[ 1 ] + k[ 2 ] * p[ 2 ];
		const float x[ 3 ] = { k[ 1 ] * p[ 2 ] - k[ 2 ] * p[ 1 ], k[ 2 ] * p[ 0 ] - k[ 0 ] * p[ 2 ], k[ 0 ] * p[ 1 ] - k[ 1 ] * p[ 0 ] };
		for ( int i = 0; i < 3; ++i )
			out[ i ] = p[ i ] * c + x[ i ] * s + k[ i ] * kp * ( 1.f - c );
	}

	inline bool unit3( float* v )
	{
		const float len = std::sqrt( v[ 0 ] * v[ 0 ] + v[ 1 ] * v[ 1 ] + v[ 2 ] * v[ 2 ] );
		if ( len < 1e-4f )
			return false;
		for ( int i = 0; i < 3; ++i )
			v[ i ] /= len;
		return true;
	}

	// orthonormal u / v ( columns u, v, u x v ) -> unit quaternion x y z w
	inline void frame_quat( const float* u, const float* v, float* q )
	{
		const float m00 = u[ 0 ], m10 = u[ 1 ], m20 = u[ 2 ], m01 = v[ 0 ], m11 = v[ 1 ], m21 = v[ 2 ];
		const float m02 = u[ 1 ] * v[ 2 ] - u[ 2 ] * v[ 1 ], m12 = u[ 2 ] * v[ 0 ] - u[ 0 ] * v[ 2 ], m22 = u[ 0 ] * v[ 1 ] - u[ 1 ] * v[ 0 ];
		const float trace = m00 + m11 + m22;
		if ( trace > 0.f ) {
			const float s = std::sqrt( trace + 1.f ) * 2.f;
			q[ 3 ] = 0.25f * s, q[ 0 ] = ( m21 - m12 ) / s, q[ 1 ] = ( m02 - m20 ) / s, q[ 2 ] = ( m10 - m01 ) / s;
		} else if ( m00 > m11 && m00 > m22 ) {
			const float s = std::sqrt( 1.f + m00 - m11 - m22 ) * 2.f;
			q[ 3 ] = ( m21 - m12 ) / s, q[ 0 ] = 0.25f * s, q[ 1 ] = ( m01 + m10 ) / s, q[ 2 ] = ( m02 + m20 ) / s;
		} else if ( m11 > m22 ) {
			const float s = std::sqrt( 1.f + m11 - m00 - m22 ) * 2.f;
			q[ 3 ] = ( m02 - m20 ) / s, q[ 0 ] = ( m01 + m10 ) / s, q[ 1 ] = 0.25f * s, q[ 2 ] = ( m12 + m21 ) / s;
		} else {
			const float s = std::sqrt( 1.f + m22 - m00 - m11 ) * 2.f;
			q[ 3 ] = ( m10 - m01 ) / s, q[ 0 ] = ( m02 + m20 ) / s, q[ 1 ] = ( m12 + m21 ) / s, q[ 2 ] = 0.25f * s;
		}
	}

	inline void tumble_frame( const float* k, const float* u0, const float* v0, const float angle, const float angle_land, const float* n, float w,
	                          float* u, float* v )
	{
		rotate3( u0, k, std::cos( angle ), std::sin( angle ), u );
		rotate3( v0, k, std::cos( angle ), std::sin( angle ), v );
		w = std::clamp( w, 0.f, 1.f );
		if ( w >= 1.f )
			return;

		float ul[ 3 ], vl[ 3 ];
		rotate3( u0, k, std::cos( angle_land ), std::sin( angle_land ), ul );
		rotate3( v0, k, std::cos( angle_land ), std::sin( angle_land ), vl );

		// flat frame on n: the landing u pressed into the plane ( v when u stands on n ), v keeps the landing side
		float uf[ 3 ], vf[ 3 ];
		const float* src = ul;
		for ( int pass = 0; pass < 3; ++pass ) {
			const float axis[ 3 ] = { 1.f, 0.f, 0.f };
			src            = pass == 0 ? ul : pass == 1 ? vl : axis;
			const float d  = n[ 0 ] * src[ 0 ] + n[ 1 ] * src[ 1 ] + n[ 2 ] * src[ 2 ];
			for ( int i = 0; i < 3; ++i )
				uf[ i ] = src[ i ] - n[ i ] * d;
			if ( unit3( uf ) )
				break;
			if ( pass == 2 ) {
				uf[ 0 ] = 0.f, uf[ 1 ] = 1.f, uf[ 2 ] = 0.f; // n along x
			}
		}
		vf[ 0 ] = n[ 1 ] * uf[ 2 ] - n[ 2 ] * uf[ 1 ], vf[ 1 ] = n[ 2 ] * uf[ 0 ] - n[ 0 ] * uf[ 2 ], vf[ 2 ] = n[ 0 ] * uf[ 1 ] - n[ 1 ] * uf[ 0 ];
		if ( vf[ 0 ] * vl[ 0 ] + vf[ 1 ] * vl[ 1 ] + vf[ 2 ] * vl[ 2 ] < 0.f )
			for ( float& x : vf )
				x = -x;

		/* correction c = flat * land^-1 is fixed per flake; apply ( 1 - w ) of it on top of the live tumble. blending toward the
		   moving tumble instead pops every time the tumble passes 180 deg from flat ( the shortest-path sign flips ) */
		float ql[ 4 ], qf[ 4 ], qt[ 4 ], c[ 4 ], p[ 4 ], q[ 4 ];
		frame_quat( ul, vl, ql );
		frame_quat( uf, vf, qf );
		frame_quat( u, v, qt );
		const auto mul = []( const float* a, const float* b, float* o ) {
			o[ 0 ] = a[ 3 ] * b[ 0 ] + a[ 0 ] * b[ 3 ] + a[ 1 ] * b[ 2 ] - a[ 2 ] * b[ 1 ];
			o[ 1 ] = a[ 3 ] * b[ 1 ] - a[ 0 ] * b[ 2 ] + a[ 1 ] * b[ 3 ] + a[ 2 ] * b[ 0 ];
			o[ 2 ] = a[ 3 ] * b[ 2 ] + a[ 0 ] * b[ 1 ] - a[ 1 ] * b[ 0 ] + a[ 2 ] * b[ 3 ];
			o[ 3 ] = a[ 3 ] * b[ 3 ] - a[ 0 ] * b[ 0 ] - a[ 1 ] * b[ 1 ] - a[ 2 ] * b[ 2 ];
		};
		const float land_inv[ 4 ] = { -ql[ 0 ], -ql[ 1 ], -ql[ 2 ], ql[ 3 ] };
		mul( qf, land_inv, c );
		if ( c[ 3 ] < 0.f ) // shortest way, decided once from fixed inputs, so it never flips mid settle
			for ( float& x : c )
				x = -x;
		// nlerp identity -> c: same hemisphere ( c w >= 0 ), never degenerate
		const float s = 1.f - w;
		float len     = 0.f;
		for ( int i = 0; i < 4; ++i ) {
			p[ i ] = c[ i ] * s + ( i == 3 ? 1.f - s : 0.f );
			len += p[ i ] * p[ i ];
		}
		len = std::sqrt( len );
		for ( float& x : p )
			x /= len;
		mul( p, qt, q );
		const float x = q[ 0 ], y = q[ 1 ], z = q[ 2 ], r = q[ 3 ];
		u[ 0 ] = 1.f - 2.f * ( y * y + z * z ), u[ 1 ] = 2.f * ( x * y + r * z ), u[ 2 ] = 2.f * ( x * z - r * y );
		v[ 0 ] = 2.f * ( x * y - r * z ), v[ 1 ] = 1.f - 2.f * ( x * x + z * z ), v[ 2 ] = 2.f * ( y * z + r * x );
	}
} // namespace n_particle_shape
