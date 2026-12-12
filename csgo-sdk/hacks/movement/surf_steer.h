#pragma once
#include <cmath>
#include <limits>

namespace surf_steer {
	inline int look_ticks( float speed, float brake_per_tick )
	{
		if ( brake_per_tick <= 0.f )
			return 3;
		return static_cast<int>( std::fmin( 32.f, std::fmax( 3.f, 2.f + std::ceil( .5f * speed / brake_per_tick ) ) ) );
	}
	constexpr float lost = -std::numeric_limits<float>::infinity();

	inline float progress( float yaw, float vx, float vy )
	{
		const float r = yaw * ( 3.14159265358979323846f / 180.f );
		return vx * std::cos( r ) + vy * std::sin( r );
	}
	inline void set_heading( float yaw, float view, float& forward, float& side )
	{
		const float r = std::remainder( yaw - view, 360.f );
		const float a = r * ( 3.14159265358979323846f / 180.f );
		// Exact axial inputs matter on a sub-ulp pin.
		forward = std::fabs( r ) == 90.f ? 0.f : 450.f * std::cos( a );
		side = r == 0.f || std::fabs( r ) == 180.f ? 0.f : -450.f * std::sin( a );
	}

	// Keys straight off the face ( still held from before a corner ) carry no side: keep going.
	inline float steer_yaw( float wish_yaw, float wall_yaw, float vel_yaw )
	{
		return std::fabs( std::remainder( wish_yaw - wall_yaw, 360.f ) ) > 135.f ? vel_yaw : wish_yaw;
	}

	inline bool into_face( float yaw, float wall_yaw )
	{
		return std::fabs( std::remainder( yaw - wall_yaw, 360.f ) ) < 75.f;
	}

	// Try the requested heading first. A turn gets at least three pinned ticks
	// before it can replace the current command.
	template <typename Probe>
	bool find( float wish_yaw, float wall_yaw, Probe probe, float& chosen, float next_wall_yaw, float gain_yaw = std::numeric_limits<float>::max() )
	{
		// keys into the face: best strafe along it, else the ride stays at 30 u/s
		if ( gain_yaw != std::numeric_limits<float>::max() && probe( gain_yaw, gain_yaw ) > lost ) {
			chosen = gain_yaw;
			return true;
		}
		const float side = std::remainder( wish_yaw - wall_yaw, 360.f ) < 0.f ? -1.f : 1.f;
		const float next_side = std::remainder( wish_yaw - next_wall_yaw, 360.f ) < 0.f ? -1.f : 1.f;
		const float headings[] = { wish_yaw, next_wall_yaw + next_side * 90.f, next_wall_yaw + next_side * 89.99f,
		                           wall_yaw - side * 90.f, wish_yaw + 45.f, wish_yaw - 45.f, next_wall_yaw + next_side * 80.f, wall_yaw + side * 90.f, wall_yaw + side * 89.99f,
		                           wall_yaw + side * 80.f, wall_yaw, wall_yaw + 180.f,
		                           wish_yaw + 90.f, wish_yaw - 90.f };
		float best = lost;
		for ( int i = 0; i < static_cast<int>( sizeof( headings ) / sizeof( headings[0] ) ); ++i ) {
			bool duplicate = false;
			for ( int j = 0; j < i; ++j )
				duplicate |= std::fabs( std::remainder( headings[i] - headings[j], 360.f ) ) < 0.001f;
			if ( duplicate )
				continue;
			const float tangent = next_wall_yaw + next_side * 90.f;
			const bool corner = std::fabs( std::remainder( wall_yaw - next_wall_yaw, 180.f ) ) > 1.f;
			float score = probe( headings[i], headings[i] );
			if ( corner && score == lost && std::fabs( std::remainder( headings[i] - tangent, 360.f ) ) > .001f )
				score = probe( headings[i], tangent );
			if ( score > best ) {
				best = score;
				chosen = headings[i];
				if ( i == 0 )
					return true;
			}
		}
		return best > lost;
	}
}
