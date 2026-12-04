#pragma once
#include <algorithm>
#include <cmath>
#include <limits>

namespace surf_steer {
	// Cast at the lip just below the feet. Back up by the hull radius so the
	// old wall can still be found on the tick between perpendicular faces.
	template <class Trace, class Try>
	bool axial_end( float x, float y, float vx, float vy, float radius, float dt,
	                float accel, float max_wish, float crop, Trace trace, Try try_press );
	// Axial outside corner. Coordinates increase away from the riding wall (a)
	// and toward the end of the lip (b). Try accepts only engine-predicted pins.
	template <class Try>
	bool round_end( float a, float b, float va, float vb, float wall, float end,
	                float dt, float accel, float max_wish, float crop, Try try_press )
	{
		const float ulp = std::nextafter( end, std::numeric_limits<float>::infinity() ) - end;
		const float target = end + 3.f * ulp;
		const float left = target - b;
		const float gap = a - wall;
		if ( dt <= 0.f || accel <= 0.f || max_wish <= 0.f || crop <= 0.f || gap < 0.f || gap > .04f || left < -( target - end ) )
			return false;
		const float brake = accel * max_wish * .85f;
		const auto press = [&]( float want_a, float want_b ) {
			const float da = want_a - va, db = want_b - vb;
			const float delta = std::hypot( da, db );
			if ( delta < 1e-8f )
				return try_press( 0.f, 0.f );
			const float na = da / delta, nb = db / delta;
			const float dot = va * na + vb * nb;
			const float wish = (std::max)( delta / accel, dot + delta );
			if ( wish > max_wish + .001f || dot + delta > 30.001f )
				return false;
			return try_press( na * wish / crop, nb * wish / crop );
		};
		if ( b > end ) {
			// Turn across the old face while putting a pin-sized press into the end face.
			for ( float speed : { .5f, .25f, .1f } )
				for ( float factor : { 1.1f, 2.f, .75f } )
					if ( press( -brake * speed, -brake * speed * ( b - end ) / (std::max)( gap, ulp ) * factor ) )
						return true;
			return false;
		}
		// Choose the largest next speed whose remaining discrete braking steps
		// fit before the transfer. Leave enough acceleration to turn on arrival.
		const float terminal = brake * .45f;
		const float allowed = std::sqrt( brake * brake + 2.f * brake * left / dt ) - brake;
		const float speed = left / dt <= terminal ? left / dt : (std::max)( vb - brake, (std::min)( vb, allowed ) );
		if ( left / dt <= terminal ) {
			for ( float adjust : { 0.f, 1.f, -1.f, 2.f, -2.f } )
				for ( float factor : { 1.01f, 2.f, 4.f, 16.f } )
					if ( press( -gap * factor / dt, speed + adjust * ulp / dt ) )
						return true;
		}
		for ( float factor : { 1.001f, 1.02f, 1.1f, 1.4f } )
			if ( press( -gap * factor / dt, speed ) )
				return true;
		return false;
	}

	template <class Trace, class Try>
	bool axial_end( float x, float y, float vx, float vy, float radius, float dt,
	                float accel, float max_wish, float crop, Trace trace, Try try_press )
	{
		const bool along_y = std::fabs( vy ) > std::fabs( vx );
		const float dir = std::copysign( 1.f, along_y ? vy : vx );
		const float tx = along_y ? 0.f : dir, ty = along_y ? dir : 0.f;
		const float b = x * tx + y * ty, vb = vx * tx + vy * ty;
		const float brake = .85f * accel * max_wish;
		if ( vb < 1.f || brake <= 0.f || dt <= 0.f )
			return false;
		const float look = (std::min)( 256.f, vb * dt * ( 2.f + vb / ( 2.f * brake ) ) + 1.f );
		for ( float sign : { 1.f, -1.f } ) {
			const float nx = along_y ? sign : 0.f, ny = along_y ? 0.f : sign;
			const float a = x * nx + y * ny;
			const float back = b - radius - .125f;
			float plane = 0.f;
			if ( !trace( a*nx + back*tx, a*ny + back*ty, (a-radius-1.f)*nx + back*tx,
			             (a-radius-1.f)*ny + back*ty, nx, ny, plane ) )
				continue;
			const float wall = plane + radius;
			if ( a < wall || a - wall > .04f )
				continue;
			const float inset = wall - radius - .125f;
			float tip = 0.f;
			if ( !trace( inset*nx + (b+look)*tx, inset*ny + (b+look)*ty, inset*nx + back*tx,
			             inset*ny + back*ty, tx, ty, tip ) || tip + radius - b > look )
				continue;
			return round_end( a, b, vx*nx + vy*ny, vb, wall, tip + radius, dt, accel, max_wish, crop,
			                  [&]( float normal, float travel ) { return try_press( normal*nx + travel*tx, normal*ny + travel*ty ); } );
		}
		return false;
	}
}
