#pragma once
#include <algorithm>
#include <cmath>
#include <limits>

namespace surf_steer {
	struct exit_face {
		float nx{}, ny{}, tx{}, ty{}, plane{};
	};

	constexpr float k_skin = .03125f; // DIST_EPSILON: a pin needs 0 < gap < this

	// Wish that turns velocity (vx,vy) into (wx,wy) in one AirAccelerate, if one exists.
	template <class Try>
	bool air_press( float vx, float vy, float wx, float wy, float accel, float max_wish, float crop, Try try_press )
	{
		const float dx = wx - vx, dy = wy - vy;
		const float delta = std::hypot( dx, dy );
		if ( delta < 1e-8f )
			return try_press( 0.f, 0.f );
		const float nx = dx / delta, ny = dy / delta;
		const float need = vx * nx + vy * ny + delta;
		const float wish = (std::max)( delta / accel, need );
		if ( wish > max_wish + .001f || need > 30.001f )
			return false;
		return try_press( nx * wish / crop, ny * wish / crop );
	}

	struct corner_move {
		float dt, accel, max_wish, crop;
		float rise; // feet over the lip, 0 .. k_skin
		float fall; // downward speed the tick moves with ( gravity * dt on a pin )

		// Part of the move spent falling onto the lip ( up to .16 at 64 tick, .64 at 128 ).
		float reach() const { return rise / ( fall * dt ); }
		// Hardest press a face this far off takes before it wins the clip over the lip.
		float most( float gap ) const
		{
			const float deep = k_skin - rise;
			return deep > 1e-4f ? .93f * ( k_skin - gap ) * fall / deep : 1e4f;
		}

		// Outside the tip, in both skins: cross both planes. The end face has to win the wall
		// clip or the speed round the corner dies. Which press wins depends on what stands on
		// the lip: brush = nearest its skin per speed, prop = crossed last.
		enum wall_kind : int { brush_wall = 1, prop_wall = 2, any_wall = 3 };
		template <class Try>
		bool turn( float gap, float past, float va, float vb, int kinds, Try try_press ) const
		{
			const float brush = ( k_skin - past ) / (std::max)( k_skin - gap, 1e-5f ), prop = past / (std::max)( gap, 1e-5f );
			for ( float share : { .9f, .6f, .35f, .2f, 0.f } ) {
				const float round = (std::max)( (std::min)( (std::min)( share * accel * max_wish, 28.f ), most( gap ) ), (std::max)( gap * 1.05f / dt, 2.f ) );
				const float least = past * 1.05f / dt;
				if ( round > most( gap ) || least > most( past ) )
					continue;
				const auto press = [&]( float into ) { return into <= most( past ) && air_press( va, vb, -round, -into, accel, max_wish, crop, try_press ); };
				if ( kinds & brush_wall )
					for ( float lead : { 1.25f, 1.08f } )
						if ( press( (std::max)( round * brush * lead, least ) ) )
							return true;
				if ( kinds & prop_wall )
					for ( float lead : { .5f, .9f } )
						if ( const float into = (std::max)( round * (std::min)( prop, 4.f ) * lead, least ); into < round * prop * .97f && press( into ) )
							return true;
			}
			return false;
		}

		// Cross the tip into its skin, only where the turn after it can work. The riding
		// face must be crossed before the hull leaves the lip: press grows as left shrinks.
		template <class Try>
		bool land( float gap, float left, float va, float vb, float least, Try try_press ) const
		{
			if ( left <= 0.f )
				return false;
			for ( float spot : { .5f, .6f, .4f, .7f, .8f, .9f, .97f, .985f, .35f, .25f, .16f, .08f } ) {
				const float past = k_skin * spot, speed = ( left + past ) / dt;
				if ( spot < least )
					continue;
				// under 1 u/s reads as stuck, not a ride
				if ( speed < 1.1f || left < reach( ) * 1.04f * ( left + past ) )
					continue;
				const corner_move safe{ dt, accel, max_wish * .96f, crop, rise, fall };
				const auto turns = [&]( int kinds ) { return safe.turn( gap, past, 0.f, speed, kinds, []( float, float ) { return true; } ); };
				const bool b = turns( brush_wall );
				if ( least > 0.f ? !b || !turns( prop_wall ) : !b && !turns( prop_wall ) )
					continue;
				for ( float into : { 1.06f, 1.6f } )
					if ( const float press = gap * into * ( left + past ) / left / dt; press <= most( gap ) && air_press( va, vb, -press, speed, accel, max_wish, crop, try_press ) )
						return true;
			}
			return false;
		}
	};

	// Ride a face along t: press sized to pin ( crosses the plane, lip still wins the clip ), rest of the accel along.
	template <class Try>
	bool follow_face( const exit_face& face, float x, float y, float vx, float vy, const corner_move& move, bool gain, Try try_press )
	{
		const float gap = x * face.nx + y * face.ny - face.plane;
		if ( gap <= 0.f || gap > k_skin || move.accel <= 0.f || move.crop <= 0.f || move.dt <= 0.f || move.fall <= 0.f )
			return false;
		const float vn = vx * face.nx + vy * face.ny, vt = vx * face.tx + vy * face.ty;
		const float lo = gap * 1.05f / move.dt, hi = (std::min)( move.most( gap ), move.accel * move.max_wish * .97f );
		if ( lo > hi )
			return false;
		const auto send = [&]( float n, float t ) { return try_press( n * face.nx + t * face.tx, n * face.ny + t * face.ty, 0.f, 0.f ); };
		// half of the 30 air cap into the wall leaves the most speed along it
		for ( float into : { std::clamp( 15.f, lo, hi ), (std::min)( lo * 1.5f, hi ), lo } ) {
			float best = 0.f, over = gain ? 30.f : 0.f;
			for ( int i = 0; i < 12 && gain; ++i ) {
				const float mid = .5f * ( best + over );
				const bool fits = air_press( vn, vt, -into, vt + mid, move.accel, move.max_wish * .98f, move.crop, []( float, float ) { return true; } );
				( fits ? best : over ) = mid;
			}
			for ( float share : { 1.f, .5f, 0.f } ) {
				if ( air_press( vn, vt, -into, vt + best * share, move.accel, move.max_wish, move.crop, send ) )
					return true;
				if ( !gain )
					break;
			}
		}
		return false;
	}

	// Axial outside corner. Coordinates increase away from the riding wall (a)
	// and toward the end of the lip (b). Try accepts only engine-predicted pins.
	template <class Try>
	bool round_end( float a, float b, float va, float vb, float wall, float end,
	                float dt, float rise, float fall, float accel, float max_wish, float crop, Try try_press )
	{
		const float gap = a - wall, left = end - b;
		if ( dt <= 0.f || fall <= 0.f || accel <= 0.f || max_wish <= 0.f || crop <= 0.f || gap <= 0.f || gap > k_skin || -left > k_skin )
			return false;
		const corner_move move{ dt, accel, max_wish, crop, (std::clamp)( rise, 0.f, k_skin ), fall };
		if ( left < 0.f )
			return move.turn( gap, -left, va, vb, corner_move::any_wall, [&]( float n, float t ) { return try_press( n, t, true ); } );
		const auto stay = [&]( float n, float t ) { return try_press( n, t, false ); };
		const float brake = accel * max_wish * .85f;
		// Brake for a spot just short of the tip: landing needs spare accel to line up.
		const float room = (std::max)( left - 1.5f * k_skin, 0.f );
		const float allowed = (std::max)( std::sqrt( brake * brake + 2.f * brake * room / dt ) - brake, 1.5f );
		const float fast = (std::max)( vb - brake, (std::min)( (std::max)( vb, 1.5f ), allowed ) );
		const auto go = [&]( float speed ) {
			for ( float into : { 1.05f, 2.f } )
				if ( air_press( va, vb, -gap * into / dt, speed, accel, max_wish, crop, stay ) )
					return true;
			return false;
		};
		// Near the tip take the speed that can land next tick, or the one after.
		const float slow = (std::max)( 1.f, vb - brake ), quick = (std::min)( 28.f, vb + brake );
		const corner_move plan{ dt, accel, max_wish * .95f, crop, move.rise, fall };
		// Deep landings first: a prop wall on the lip can stick .01 out past the end face.
		for ( float least : { .34f, 0.f } ) {
			if ( move.land( gap, left, va, vb, least, stay ) )
				return true;
			const auto lands = [&]( float l, float v ) { return plan.land( gap, l, 0.f, v, least, []( float, float ) { return true; } ); };
			if ( slow >= quick || left - slow * dt >= 2.f * brake * dt )
				continue;
			for ( int i = 0; i < 32; ++i ) {
				const float speed = quick + ( slow - quick ) * ( i / 31.f );
				if ( lands( left - speed * dt, speed ) && go( speed ) )
					return true;
			}
			for ( int i = 0; i < 16; ++i ) {
				const float speed = quick + ( slow - quick ) * ( i / 15.f );
				const float next_slow = (std::max)( 1.f, speed - brake ), next_quick = (std::min)( 28.f, speed + brake );
				for ( int j = 0; j < 24; ++j ) {
					const float then = next_quick + ( next_slow - next_quick ) * ( j / 23.f );
					if ( lands( left - ( speed + then ) * dt, then ) ) {
						if ( go( speed ) )
							return true;
						break;
					}
				}
			}
		}
		return go( fast );
	}

	// Why a steer tick did not round a corner ( debug log ).
	enum corner_why : int { why_slow, why_no_face, why_gap, why_no_tip, why_back_off, why_refused, why_ok };

	// Find riding face and its first end at the pinning edge, then round it.
	template <class Trace, class Try>
	bool axial_end( float x, float y, float vx, float vy, float radius, float dt, float rise, float fall,
	                float accel, float max_wish, float crop, Trace trace, Try try_press, exit_face& exit, bool back_off = false, int* why = nullptr )
	{
		const bool along_y = std::fabs( vy ) > std::fabs( vx );
		const float dir = std::copysign( 1.f, along_y ? vy : vx );
		const float tx = along_y ? 0.f : dir, ty = along_y ? dir : 0.f;
		const float b = x * tx + y * ty, vb = vx * tx + vy * ty;
		const float brake = .85f * accel * max_wish;
		int dummy = 0;
		int& stop = why ? *why : dummy;
		stop = why_slow;
		if ( vb < 1.f || brake <= 0.f || dt <= 0.f )
			return false;
		stop = why_no_face;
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
			if ( a < wall || a - wall > k_skin ) {
				stop = why_gap;
				continue;
			}
			const float inset = wall - radius - .125f;
			// Walk out from the hull: first open spot = this lip's end, not the far side of a gap.
			constexpr float k_step = 8.f;
			float tip = 0.f;
			bool found = false;
			for ( float s = back; !found && s < back + look; s += k_step )
				found = trace( inset*nx + (s+k_step)*tx, inset*ny + (s+k_step)*ty, inset*nx + s*tx, inset*ny + s*ty, tx, ty, tip );
			stop = why_no_tip;
			if ( !found || tip + radius - b > look )
				continue;
			// keys pull back: let go while still on the lip, never half way round
			stop = why_back_off;
			if ( back_off && b < tip + radius )
				return false;
			const bool ok = round_end( a, b, vx*nx + vy*ny, vb, wall, tip + radius, dt, rise, fall, accel, max_wish, crop,
			                  [&]( float n, float t, bool turn ) {
				                  // a turn has to come out moving along the new face
				                  return try_press( n*nx + t*tx, n*ny + t*ty, turn ? -nx : 0.f, turn ? -ny : 0.f );
			                  } );
			stop = ok ? why_ok : why_refused;
			if ( ok && b > tip + radius )
				exit = { tx, ty, -nx, -ny, tip + radius };
			return ok;
		}
		return false;
	}

	// Axial face the hull rides at the pinning edge, t along ( dx, dy ). Samples the hull's whole side: past a corner only its tail is on.
	template <class Trace>
	bool riding_face( float x, float y, float dx, float dy, float radius, Trace trace, exit_face& out )
	{
		for ( int k = 0; k < 4; ++k ) {
			const float nx = k < 2 ? ( k ? -1.f : 1.f ) : 0.f, ny = k < 2 ? 0.f : ( k == 2 ? 1.f : -1.f );
			const float side = -ny * dx + nx * dy < 0.f ? -1.f : 1.f, tx = -ny * side, ty = nx * side;
			for ( float s : { 0.f, radius - .125f, .125f - radius } ) {
				const float px = x + tx * s, py = y + ty * s;
				float plane = 0.f;
				if ( !trace( px, py, px - nx * ( radius + 1.f ), py - ny * ( radius + 1.f ), nx, ny, plane ) )
					continue;
				const float gap = x * nx + y * ny - plane - radius;
				if ( gap <= 0.f || gap > k_skin )
					continue;
				out = { nx, ny, tx, ty, plane + radius };
				return true;
			}
		}
		return false;
	}
}
