#pragma once
/* auto ladder runboost timing, pure ( tools\ladder_boost_test.cpp ).
   they land on you = they take your vz ( gamemovement.cpp SetGroundEntity base.z ), next cmd CheckMovingGround adds it as speed and
   PlayerMove drops the ground over 250 = launched. your head reaching their feet first clips your vz to 0 = dead landing */

namespace n_ladder_boost
{
	constexpr float k_touch    = 2.f;   /* CategorizePosition ground probe */
	constexpr float k_land_vz  = 140.f; /* NON_JUMP_VELOCITY: rising faster never lands */
	constexpr float k_leave_vz = 250.f;
	constexpr int k_look = 8, k_run = 6;

	inline bool launches( const float climb, const float dt ) { return climb * ( 1.f + dt * 0.5f ) > k_leave_vz; }

	/* vz = speed at the end of a tick; exact for the engine's half gravity split */
	inline float rise( const float vz, const float g, const float t ) { return vz * t - 0.5f * g * t * t; }

	/* stand still `start` cmds, climb `ticks`: do they land while you climb? gap = their feet over your head at this cmd,
	   shift = ticks they are really ahead of that guess */
	inline bool lands( const float gap, const float vz, const float climb, const float g, const float dt, const int shift, const int start,
	                   const int ticks )
	{
		float head = 0.f, feet = gap + rise( vz, g, dt * static_cast< float >( shift ) );
		if ( feet <= k_touch )
			return false;
		for ( int k = 0; k < start + ticks; ++k ) {
			const bool up = k >= start;
			if ( up && ( head += climb * dt ) >= feet )
				return false;
			const float n = static_cast< float >( shift + k );
			feet          = gap + rise( vz, g, dt * ( n + 1.f ) );
			if ( feet - head <= k_touch && vz - g * dt * ( n + 0.5f ) <= k_land_vz )
				return up;
		}
		return false;
	}

	struct plan_t {
		int start = -1, ticks = 0, score = 0;
	};

	/* server order ( you or them first ) = half a tick either way, ping guess = whole ones: 6 shifts, middle two likeliest.
	   tie = latest start, the next snapshot knows more */
	inline plan_t plan( const float gap, const float vz, const float climb, const float g, const float dt )
	{
		constexpr int k_weight[ 6 ] = { 1, 3, 6, 6, 3, 1 };
		plan_t best;
		for ( int start = k_look; start >= 0; --start )
			for ( int ticks = 1; ticks <= k_run; ++ticks ) {
				int score = 0;
				for ( int s = 0; s < 6; ++s )
					score += lands( gap, vz, climb, g, dt, s - 2, start, ticks ) ? k_weight[ s ] : 0;
				if ( score > best.score )
					best = { start, ticks, score };
			}
		return best;
	}
}
