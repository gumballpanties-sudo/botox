#pragma once
#include "movement.h"
#include "surf_corner.h"
#include "surf_steer.h"
#include "texturebug.h"
#include "texturebug_common.h"

extern void botox_dbg_log( const char* fmt, ... );

namespace surf_steer {
	inline exit_face corner_exit{};
	inline int exit_command = -1;
	inline int exit_ticks = 0;
	inline float lip_z = 0.f;
	inline int lip_command = -1;

	// Lips are brush tops. A prop wall on one shares its plane but reads a hair off ( n -0.00 -1.00 ) and hid the corner ( nuke trim 2723, log 12-12 ).
	class c_trace_filter_lip : public i_trace_filter
	{
	public:
		bool should_hit_entity( c_base_entity* entity, int ) override
		{
			if ( !entity || ( entity->get_ref_ehandle( ) >> 16 ) == ( 1u << 15 ) )
				return false;
			const auto col = entity->get_collideable( );
			return col && col->get_solid( ) == 1 /* SOLID_BSP */ && !( col->get_solid_flags( ) & ( n_tb::k_fsolid_trigger | n_tb::k_fsolid_not_solid ) );
		}
		e_trace_type get_trace_type( ) const override { return e_trace_type::trace_type_everything_filter_props; }
	};

	// slide_yaw set = no corner: ride the face with a sized press, along that yaw ( gain = speed up, else coast )
	template <class Probe>
	bool corner_cmd( c_user_cmd& out, const c_vector& org, const c_vector& vel, float accel, float wish, float crop,
	                 float output_yaw, Probe probe, const float* slide_yaw = nullptr, bool gain = false )
	{
		const auto col = g_ctx.m_local->get_collideable( );
		if ( !col )
			return false;
		c_trace_filter_lip filter;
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
		const auto on_lip = []( float dz ) { return dz <= 0.f && dz >= -k_skin - 1e-3f; };
		const auto try_press = [&]( float x, float y, float go_x, float go_y ) {
			c_user_cmd trial = out;
			set( trial, x, y, trial.m_view_point.m_y );
			if ( !probe( trial ) )
				return false;
			// probe leaves the predicted player in place
			const c_vector end_vel = g_ctx.m_local->get_velocity( );
			if ( ( go_x || go_y ) && end_vel.m_x * go_x + end_vel.m_y * go_y < 1.f )
				return false;
			set( out, x, y, output_yaw );
			if ( on_lip( g_prediction.m_last_face_dz ) ) {
				lip_z = org.m_z + g_prediction.m_last_face_dz;
				lip_command = out.m_command_number;
			}
			return true;
		};
		const float dt = n_tick::engine_interval( );
		const float fall = -2.f * g_prediction.get_engine_target_predict_z_velocity( );
		// feet over the lip: last accepted press saw it, else the live cmd's own pin
		const float rise = lip_command == out.m_command_number - 1 && on_lip( lip_z - org.m_z ) ? org.m_z - lip_z
		                 : on_lip( g_prediction.m_pin_face_dz ) ? -g_prediction.m_pin_face_dz
		                 : on_lip( g_texturebug.m_sent_face_dz ) ? -g_texturebug.m_sent_face_dz : k_skin;
		const corner_move move{ dt, accel, wish, crop, rise, fall };
		if ( slide_yaw ) {
			const float r = deg2rad( *slide_yaw );
			exit_face face{};
			return riding_face( org.m_x, org.m_y, std::cosf( r ), std::sinf( r ), col->get_obb_maxs().m_x, trace, face ) &&
			       follow_face( face, org.m_x, org.m_y, vel.m_x, vel.m_y, move, gain, try_press );
		}
		if ( out.m_command_number == exit_command + 1 && exit_ticks > 0 &&
		     follow_face( corner_exit, org.m_x, org.m_y, vel.m_x, vel.m_y, move, true, try_press ) ) {
			--exit_ticks;
			exit_command = out.m_command_number;
			return true;
		}
		const float key_f = g_movement.m_user_forward_move_raw, key_s = g_movement.m_user_side_move_raw;
		const bool back_off = ( key_f || key_s ) && progress( g_ctx.old_view_point.m_y + rad2deg( std::atan2f( -key_s, key_f ) ), vel.m_x, vel.m_y ) < -.7f * vel.length_2d( );
		exit_face next{};
		int why = why_slow;
		const bool ok = axial_end( org.m_x, org.m_y, vel.m_x, vel.m_y, col->get_obb_maxs().m_x, dt, rise, fall, accel, wish, crop, trace, try_press, next, back_off, &why );
		static int last_why = -1;
		if ( why != last_why ) {
			constexpr const char* k_why[] = { "slow", "no face", "gap", "no tip", "back off", "refused", "ok" };
			botox_dbg_log( "CORNER: %s org=%.6f,%.6f,%.6f vel=%.2f,%.2f rise=%.5f%s", k_why[ why ], org.m_x, org.m_y, org.m_z, vel.m_x, vel.m_y, rise,
			               lip_command == out.m_command_number - 1 ? "" : " guess" );
			last_why = why;
		}
		if ( ok && ( next.nx || next.ny ) ) {
			corner_exit = next;
			exit_command = out.m_command_number;
			exit_ticks = 3;
		}
		return ok;
	}
}
