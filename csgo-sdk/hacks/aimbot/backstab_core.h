#pragma once
/* grimv5 knife_assist geometry. no game deps ( tools\backstab_test.bat ). V = any { m_x, m_y, m_z } */
#include <algorithm>
#include <cmath>
#include <utility>

namespace n_backstab
{
	/* weapon_knife.cpp:29-33: KNIFE_RANGE_SHORT, head_hull */
	inline constexpr float k_range   = 32.f;
	inline constexpr float k_hull_xy = 16.f;
	inline constexpr float k_hull_z  = 18.f;

	inline bool flat_unit( float& x, float& y )
	{
		const float length = std::sqrt( x * x + y * y );
		if ( !std::isfinite( length ) || length <= 0.001f )
			return false;

		x /= length;
		y /= length;
		return true;
	}

	/* rear cone off the victim's yaw ( weapon_knife.cpp:416 dot > 0.475 ) + grimv5's own two: you face them, not head on */
	template < class V >
	bool can_backstab( const V& attack_forward, const float victim_yaw_deg, const V& local_origin, const V& victim_origin )
	{
		float to_x = victim_origin.m_x - local_origin.m_x, to_y = victim_origin.m_y - local_origin.m_y;
		float at_x = attack_forward.m_x, at_y = attack_forward.m_y;
		if ( !flat_unit( to_x, to_y ) || !flat_unit( at_x, at_y ) )
			return false;

		const float yaw  = victim_yaw_deg * ( 3.14159265358979323846f / 180.f );
		const float vf_x = std::cos( yaw ), vf_y = std::sin( yaw );

		return to_x * vf_x + to_y * vf_y > 0.475f && to_x * at_x + to_y * at_y > 0.5f && at_x * vf_x + at_y * vf_y > -0.3f;
	}

	/* slab test, fraction = entry along start -> end ( 0 = starts inside ) */
	template < class V >
	bool segment_hits_box( const V& start, const V& end, const V& mins, const V& maxs, float& fraction )
	{
		const float s[ 3 ] = { start.m_x, start.m_y, start.m_z }, e[ 3 ] = { end.m_x, end.m_y, end.m_z };
		const float lo[ 3 ] = { mins.m_x, mins.m_y, mins.m_z }, hi[ 3 ] = { maxs.m_x, maxs.m_y, maxs.m_z };

		float entry = 0.f, exit = 1.f;
		for ( int axis = 0; axis < 3; ++axis ) {
			const float delta = e[ axis ] - s[ axis ];
			if ( std::fabs( delta ) <= 0.000001f ) {
				if ( s[ axis ] < lo[ axis ] || s[ axis ] > hi[ axis ] )
					return false;
				continue;
			}

			float near_fraction = ( lo[ axis ] - s[ axis ] ) / delta;
			float far_fraction  = ( hi[ axis ] - s[ axis ] ) / delta;
			if ( near_fraction > far_fraction )
				std::swap( near_fraction, far_fraction );

			entry = ( std::max )( entry, near_fraction );
			exit  = ( std::min )( exit, far_fraction );
			if ( entry > exit )
				return false;
		}

		fraction = entry;
		return entry >= 0.f && entry <= 1.f;
	}

	/* world box of a player + where to aim ( box centre at eye height, 1u inside top / bottom ) + box point nearest the eye */
	template < class V >
	bool aim_data( const V& origin, const V& mins, const V& maxs, const V& eye, V& world_mins, V& world_maxs, V& aim_point, V& closest )
	{
		world_mins.m_x = origin.m_x + mins.m_x, world_mins.m_y = origin.m_y + mins.m_y, world_mins.m_z = origin.m_z + mins.m_z;
		world_maxs.m_x = origin.m_x + maxs.m_x, world_maxs.m_y = origin.m_y + maxs.m_y, world_maxs.m_z = origin.m_z + maxs.m_z;

		const auto finite = []( const V& v ) { return std::isfinite( v.m_x ) && std::isfinite( v.m_y ) && std::isfinite( v.m_z ); };
		if ( !finite( world_mins ) || !finite( world_maxs ) || !finite( eye ) || world_mins.m_x > world_maxs.m_x || world_mins.m_y > world_maxs.m_y ||
		     world_mins.m_z > world_maxs.m_z )
			return false;

		aim_point.m_x = ( world_mins.m_x + world_maxs.m_x ) * 0.5f;
		aim_point.m_y = ( world_mins.m_y + world_maxs.m_y ) * 0.5f;
		aim_point.m_z = ( world_mins.m_z + world_maxs.m_z ) * 0.5f;

		const float torso_min = world_mins.m_z + 1.f, torso_max = world_maxs.m_z - 1.f;
		if ( torso_min <= torso_max )
			aim_point.m_z = std::clamp( eye.m_z, torso_min, torso_max );

		closest.m_x = std::clamp( eye.m_x, world_mins.m_x, world_maxs.m_x );
		closest.m_y = std::clamp( eye.m_y, world_mins.m_y, world_maxs.m_y );
		closest.m_z = std::clamp( eye.m_z, world_mins.m_z, world_maxs.m_z );
		return true;
	}
}
