#pragma once
#include "surf_corner.h"
#include "texturebug_common.h"

namespace surf_steer {
	template <class Probe>
	bool corner_cmd( c_user_cmd& out, const c_vector& org, const c_vector& vel, float accel, float wish, float crop,
	                 float output_yaw, Probe probe )
	{
		const auto col = g_ctx.m_local->get_collideable( );
		if ( !col )
			return false;
		n_tb::c_trace_filter_tb_world_props filter( g_ctx.m_local );
		const float z = org.m_z + col->get_obb_mins().m_z - .125f;
		const auto trace = [&]( float x, float y, float ex, float ey, float nx, float ny, float& plane ) {
			trace_t hit{};
			ray_t line( c_vector( x, y, z ), c_vector( ex, ey, z ) );
			g_interfaces.m_engine_trace->trace_ray( line, mask_playersolid, &filter, &hit );
			if ( hit.m_start_solid || hit.m_all_solid || hit.m_fraction >= 1.f ||
			     hit.m_plane.m_normal.m_x != nx || hit.m_plane.m_normal.m_y != ny || botox_is_ladder_trace( hit ) )
				return false;
			plane = n_tb::hull_plane_dist( hit, {}, {} );
			return true;
		};
		const auto set = []( c_user_cmd& c, float x, float y, float yaw ) {
			const float r = deg2rad( yaw );
			c.m_forward_move = x * std::cosf( r ) + y * std::sinf( r );
			c.m_side_move = x * std::sinf( r ) - y * std::cosf( r );
			c.m_buttons &= ~( in_forward | in_back | in_moveleft | in_moveright );
		};
		return axial_end( org.m_x, org.m_y, vel.m_x, vel.m_y, col->get_obb_maxs().m_x,
		                  g_interfaces.m_global_vars_base->m_interval_per_tick, accel, wish, crop, trace, [&]( float x, float y ) {
			c_user_cmd trial = out;
			set( trial, x, y, trial.m_view_point.m_y );
			if ( !probe( trial ) )
				return false;
			set( out, x, y, output_yaw );
			return true;
		} );
	}
}
