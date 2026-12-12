#include "movement_internal.h"
#include <algorithm>
#include <cfloat>
#include <cmath>
#include "texturebug_common.h"

float difference( float a, float b )
{
	return std::fabsf( std::fabsf( a ) - std::fabsf( b ) );
}

/* flush moves = tb's ( texturebug.cpp texture_bug ), your stance, never a flip. every push past the gap is a hard hit: the hull parks
   0.03125 off the plane ( cmodel.cpp enter frac ( d1 - DIST_EPSILON ) / ( d1 - d2 ) ) where no seam pin exists, so the old contact
   push handed tb / wc their worst start. lab tb2_lab aa_run AA_MODE 2 */
namespace
{
	constexpr float k_aa_eps   = 0.03125f;
	constexpr float k_aa_touch = k_aa_eps * 1.3f;
	constexpr int k_aa_rungs   = 48;
	constexpr int k_aa_keys    = in_forward | in_back | in_moveleft | in_moveright;

	int s_park_margin = 0, s_park_cmd = -1;
	float s_park_from = 0.f, s_park_to = 0.f;
	float s_park_wx = 0.f, s_park_wy = 0.f;
	/* server pinned you stuck ( xy < 1 ) right after a park we simmed free: flush is a coin flip on this wall, park off till ground.
	   10-07 20:26 log: 26 / 41 stuck pins came the tick after a flush park ( wc's, same sim vs server split ) */
	bool s_park_off = false;

	void aa_world_wish( const c_user_cmd& c, float& x, float& y )
	{
		const float a = deg2rad( c.m_view_point.m_y );
		x             = c.m_forward_move * std::cosf( a ) + c.m_side_move * std::sinf( a );
		y             = c.m_forward_move * std::sinf( a ) - c.m_side_move * std::cosf( a );
	}

	void aa_flush_drop( )
	{
		s_park_margin = 0;
		s_park_cmd    = -1;
	}

	struct aa_flush_t {
		struct end_t {
			bool ok = false, cut = false, pin = false, head = false, stuck = false, ground = false, next_stuck = false;
			c_vector org{ }, vel{ };
		};

		c_base_entity* local = nullptr;
		const n_tick::c_sim_budget* budget = nullptr;
		c_user_cmd in{ };
		c_vector n{ }, org{ }, vel{ };
		int frame = 0, sims = 0;
		float gap = 0.f, ulp = 1e-7f, ipt = 0.f, k_acc = 0.f, pin = 0.f, xy0 = 0.f, yaw_in = 0.f, v_old = 0.f;
		bool duck = false, ducked0 = false, rising = false, user_dies = false, user_pins = false, user_stuck = false;

		bool init( const c_user_cmd* cmd, const c_vector& wall_n, const float plane_dist, const c_vector& maxs, const n_tick::c_sim_budget& b )
		{
			local  = g_ctx.m_local;
			budget = &b;
			ipt    = g_interfaces.m_global_vars_base ? g_interfaces.m_global_vars_base->m_interval_per_tick : 0.f;
			if ( !local || ipt <= 0.f )
				return false;
			in    = *cmd;
			frame = g_interfaces.m_prediction->m_commands_predicted - 1;
			g_prediction.restore_entity_to_predicted_frame( frame );
			n_tb::s_pred_dirty = true;
			org     = local->get_origin( );
			vel     = local->get_velocity( );
			ducked0 = ( local->get_flags( ) & e_flags::fl_ducking ) != 0;
			duck    = ( in.m_buttons & in_duck ) != 0;
			pin     = g_prediction.get_engine_target_predict_z_velocity( );
			rising  = vel.m_z + pin > 1e-3f;
			xy0     = vel.length_2d( );
			n       = c_vector( wall_n.m_x, wall_n.m_y, 0.f );
			gap     = org.m_x * n.m_x + org.m_y * n.m_y - plane_dist - ( std::fabsf( n.m_x ) * maxs.m_x + std::fabsf( n.m_y ) * maxs.m_y );
			yaw_in  = rad2deg( std::atan2f( -n.m_y, -n.m_x ) );
			v_old   = -( vel.m_x * n.m_x + vel.m_y * n.m_y );
			static auto sv_airaccelerate = g_interfaces.m_convar->find_var( "sv_airaccelerate" );
			k_acc = ( sv_airaccelerate ? sv_airaccelerate->get_float( ) : 12.f ) * ipt * local->get_surface_friction( );
			/* the circle ray is 1u: a gap off that = a plane that isn't this hull's face ( 10-07 log: park "from=4188" ) */
			if ( k_acc <= 0.f || gap < -0.1f || gap > 1.5f )
				return false;
			/* slanted wall: sim vs server split past ulps ( 23:40 log n 0.71 -0.70 plan 0.000036 got 0.001072 ), hull 3e-5 off = every
			   move zeroed, rise killed. old pushes park 0.03125 off there like the engine */
			if ( std::fminf( std::fabsf( n.m_x ), std::fabsf( n.m_y ) ) > 1e-3f ) {
				aa_outs[ aa_out_slant ]++;
				return false;
			}
			const float coord = std::max( std::fabsf( org.m_x * n.m_x ), std::fabsf( org.m_y * n.m_y ) );
			int ex            = 0;
			std::frexp( coord, &ex );
			if ( coord > 0.f )
				ulp = std::ldexp( 1.f, ex - 24 );

			/* a server that won't take the planned park ( offline listen server refuses 1 ulp from 0.03125 ) -> keep margin ulps.
			   any stuck arrival on a wall, not just park + 1: 10-07 23:14 log 30 TBC: as on slanted walls, poff=0 */
			if ( !s_park_off && xy0 < 1.f && std::fabsf( vel.m_z - pin ) < 1e-3f ) {
				s_park_off = true;
				aa_outs[ aa_out_park_off ]++;
			}
			if ( s_park_cmd >= 0 && cmd->m_command_number == s_park_cmd + 1 ) {
				if ( s_park_from - gap < 0.5f * ( s_park_from - s_park_to ) || ( s_park_to < 0.5f * k_aa_eps && gap > 0.9f * k_aa_eps ) ) {
					s_park_margin = s_park_margin ? s_park_margin * 2 : 2;
					if ( GET_VARIABLE( g_variables.m_debug_log, bool ) )
						botox_dbg_log( "AA: park refused from=%.6f plan=%.6f got=%.6f margin=%d", s_park_from, s_park_to, gap, s_park_margin );
				} else
					s_park_margin = 0;
			}
			s_park_cmd = -1;

			const end_t e = sim( in );
			user_dies     = e.ok && dies( e );
			user_pins     = e.pin;
			/* slanted wall, hull ulps off: your move zeroes xy + vz ( air stuck, rise killed ). keep would send it as is */
			user_stuck    = e.ok && e.stuck;
			if ( user_stuck && GET_VARIABLE( g_variables.m_debug_log, bool ) )
				botox_dbg_log( "AA: stuck gap=%.6f n=%.2f %.2f xy=%.1f vz=%.2f", gap, n.m_x, n.m_y, xy0, vel.m_z );
			return !e.cut;
		}

		bool dies( const end_t& e ) const { return xy0 > 50.f && e.vel.length_2d( ) < 0.2f * xy0; }

		/* engine order like tb pred_simulate / wc: leaf list bounds from the last move's max speed, else ulp-close sims miss brushes */
		end_t sim( c_user_cmd c, const c_user_cmd* next = nullptr )
		{
			end_t e;
			if ( sims > 0 && budget->expired( ) ) {
				e.cut = true;
				return e;
			}
			g_prediction.restore_entity_to_predicted_frame( frame );
			g_prediction.m_bounds_max_speed = g_prediction.m_real_max_speed;
			g_prediction.begin( local, &c );
			g_prediction.end( local );
			g_prediction.m_bounds_max_speed = 0.f;
			n_tb::s_pred_dirty              = true;
			++sims;
			e.ok     = local->get_move_type( ) == e_move_types::move_type_walk;
			e.ground = ( local->get_flags( ) & e_flags::fl_onground ) != 0;
			e.org    = local->get_origin( );
			e.vel    = local->get_velocity( );
			const bool pinned = e.ok && !e.ground && std::fabsf( e.vel.m_z - pin ) < 1e-3f;
			e.pin    = pinned && e.vel.length_2d( ) >= 1.f && vel.m_z + pin < 0.f;
			e.stuck  = pinned && e.vel.length_2d( ) < 1.f;
			/* touch list's first flat +z face over START feet: > 1u = head crossed a brush bottom = texture bug. no face = sloped / disp lip */
			e.head = g_prediction.m_last_face_dz != n_prediction::impl_t::k_no_face && g_prediction.m_last_face_dz > 1.f;
			/* + your move one tick on: park ends clean but the next move off a slanted wall's ulp gap zeroes ( 10-07 23:14 log ) */
			if ( next && e.ok && !e.ground && !budget->expired( ) ) {
				c_user_cmd c2                   = *next;
				g_prediction.m_bounds_max_speed = g_prediction.m_real_max_speed;
				g_prediction.begin( local, &c2 );
				g_prediction.end( local );
				g_prediction.m_bounds_max_speed = 0.f;
				++sims;
				const c_vector v2 = local->get_velocity( );
				e.next_stuck      = local->get_move_type( ) == e_move_types::move_type_walk && !( local->get_flags( ) & e_flags::fl_onground ) &&
				               std::fabsf( v2.m_z - pin ) < 1e-3f && v2.length_2d( ) < 1.f;
			}
			return e;
		}

		/* into-wall speed v_old -> v_t in one AirAccelerate, straight at the wall ( < 0 = straight out ) */
		c_user_cmd press( const float v_t ) const
		{
			const float crop = ( duck || ducked0 ) ? 0.34f : 1.f;
			float w          = v_t >= v_old ? std::max( ( v_t - v_old ) / k_acc, v_t ) : -std::max( ( v_old - v_t ) / k_acc, -v_t );
			w                = std::clamp( w / crop, -450.f, 450.f );
			c_user_cmd c     = in;
			c.m_forward_move = std::fabsf( w );
			c.m_side_move    = 0.f;
			n_tb::move_fix_to_yaw( w >= 0.f ? yaw_in : yaw_in + 180.f, c );
			c.m_buttons &= ~k_aa_keys;
			return c;
		}

		static void commit( c_user_cmd* cmd, const c_user_cmd& c )
		{
			cmd->m_forward_move = c.m_forward_move;
			cmd->m_side_move    = c.m_side_move;
			cmd->m_buttons      = c.m_buttons;
		}

		/* touching + falling: dx ladder from the smallest crossing press up to the head pin bound, ulp steps, send the pinning run's
		   middle. rising pins = head bounces off your rise, tb's call ( lab: same rides, fewer bounces, max sims 64 -> 40 ) */
		bool fine( c_user_cmd* cmd )
		{
			if ( gap > k_aa_touch || rising )
				return false;
			const float g  = std::max( gap, 1e-7f );
			const float dz = std::fabsf( ( vel.m_z + pin ) * ipt ) + 1e-4f;
			const float hp = ( duck || ducked0 ) ? 54.f : 72.f;
			const float hi = std::max( ( k_aa_eps - g ) * dz / ( hp + k_aa_eps ), g * 1.5f );
			const float step = 1.4f;
			float run[ k_aa_rungs ];
			int run_n = 0, k = 0;
			for ( float dx = g * 1.0005f + 1e-7f; dx <= hi && k < k_aa_rungs; dx = std::max( dx * step, dx + ulp ), ++k ) {
				const end_t e = sim( press( dx / ipt ) );
				if ( e.cut )
					break;
				if ( e.pin && !e.head && ( user_dies || !dies( e ) ) )
					run[ run_n++ ] = dx;
				else if ( run_n )
					break;
			}
			if ( !run_n )
				return false;
			commit( cmd, press( run[ run_n / 2 ] / ipt ) );
			return true;
		}

		/* park: tightest press that ends short of the plane with no hit ( a hit clips v_in, parks 0.03125 ), never under margin ulps */
		bool park( c_user_cmd* cmd )
		{
			if ( gap <= 0.f || s_park_margin > 16 || s_park_off )
				return false;
			static const float k_keep[] = { 0.000001f, 0.0001f, 0.002f, 0.05f, 0.3f };
			const float floor_gap       = static_cast< float >( std::max( s_park_margin, 1 ) ) * ulp;
			float last_end              = -1.f;
			for ( const float keep : k_keep ) {
				const float end = std::max( gap * keep, floor_gap );
				if ( end >= gap )
					break;
				if ( end == last_end )
					continue;
				last_end           = end;
				const c_user_cmd c = press( ( gap - end ) / ipt );
				const end_t e      = sim( c, &in );
				if ( e.cut )
					break;
				if ( !e.ok || e.ground || e.stuck || e.next_stuck )
					continue;
				const float g1     = ( e.org.m_x - org.m_x ) * n.m_x + ( e.org.m_y - org.m_y ) * n.m_y + gap;
				const bool touched = -( e.vel.m_x * n.m_x + e.vel.m_y * n.m_y ) <= 1e-3f;
				if ( g1 > 0.f && g1 < gap && !touched && g1 >= floor_gap * 0.5f && ( user_dies || !dies( e ) ) ) {
					commit( cmd, c );
					s_park_cmd  = cmd->m_command_number;
					s_park_from = gap;
					s_park_to   = g1;
					aa_world_wish( c, s_park_wx, s_park_wy );
					return true;
				}
			}
			return false;
		}

		/* your move dead-stops while flush ( next brush's lip sticks out under 0.03125 ): step off to the smallest gap that keeps the slide */
		bool unstick( c_user_cmd* cmd )
		{
			if ( ( !user_dies && !user_stuck ) || gap > k_aa_touch )
				return false;
			for ( const float to : { k_aa_eps, 0.125f, 0.5f } ) {
				const c_user_cmd c = press( -( to - gap ) / ipt );
				const end_t e      = sim( c );
				if ( e.cut )
					break;
				if ( e.ok && !e.stuck && !dies( e ) ) {
					commit( cmd, c );
					return true;
				}
			}
			return false;
		}
	};

	/* pixel jump ( route_pj_creep without a marker ): a floor top under a hull k_creep_gap off the face, caught falling within
	   k_pj_ticks, that a hull 0.03125 off ( where every hard push parks it ) misses = a lip only a hull INSIDE it lands ( vertical
	   categorize trace, cmodel both-ends-outside = no hit ). skin lips ( vphysics near miss ) never hit a long sweep: not seen */
	constexpr int k_pj_ticks   = 10;
	constexpr float k_pj_catch = 1.96875f;
	bool s_pj_armed            = false;
	float s_pj_top             = 0.f;

	/* your hull walks through this player = engine move filter ( gamemovement.cpp CTraceFilterSkipTwoEntitiesAndCheckTeamMask +
	   CCSGameRules::ShouldCollide ): noblock group, or teammate under mp_solid_teammates 0 / 2 ( 2: head on boots stays solid ) */
	bool aa_player_passable( c_base_entity* local, c_base_entity* e )
	{
		const unsigned int handle = e->get_ref_ehandle( );
		if ( ( handle >> 16 ) == ( 1u << 15 ) )
			return false; /* static prop */
		const int index = static_cast< int >( handle & 0xFFFF );
		if ( index < 1 || index > 64 || g_interfaces.m_client_entity_list->get< c_base_entity >( index ) != e || !e->is_player( ) )
			return false;
		switch ( e->get_collision_group( ) ) {
		case e_collision_group::collision_group_debris:
		case e_collision_group::collision_group_debris_trigger:
		case e_collision_group::collision_group_interactive_debris:
		case e_collision_group::collision_group_in_vehicle:
		case e_collision_group::collision_group_door_blocker:
		case e_collision_group::collision_group_dissolving:
		case e_collision_group::collision_group_pushaway:
			return true;
		default:
			break;
		}
		const int solid = g_convars.int_or( HASH_BT( "mp_solid_teammates" ), 1 );
		const int team  = local->get_team( );
		if ( ( solid != 0 && solid != 2 ) || ( team != 2 && team != 3 ) || e->get_team( ) != team )
			return false;
		if ( solid == 0 || local->get_move_type( ) == e_move_types::move_type_ladder || e->get_move_type( ) == e_move_types::move_type_ladder )
			return true;
		const auto ca = local->get_collideable( );
		const auto cb = e->get_collideable( );
		if ( !ca || !cb )
			return true;
		const float za = local->get_abs_origin( ).m_z, zb = e->get_abs_origin( ).m_z;
		return !( za + ca->get_obb_mins( ).m_z + 0.0001 > zb + cb->get_obb_maxs( ).m_z || zb + cb->get_obb_mins( ).m_z + 0.0001 > za + ca->get_obb_maxs( ).m_z );
	}

	bool aa_hits( c_base_entity* local, c_base_entity* e ) { return e && e != local && !aa_player_passable( local, e ); }

	bool aa_pj_lip( const trace_t& wall, const c_vector& o, const c_vector& mins, const c_vector& maxs, float& gap, float& top, int& ticks )
	{
		const c_vector& n = wall.m_plane.m_normal;
		const float dt    = n_tick::engine_interval( );
		gap = o.m_x * n.m_x + o.m_y * n.m_y - n_tb::hull_plane_dist( wall, mins, maxs ) - ( std::fabsf( n.m_x ) * maxs.m_x + std::fabsf( n.m_y ) * maxs.m_y );
		if ( gap < -0.01f || gap > 1.f || dt <= 0.f )
			return false;
		/* slanted wall: sim vs server hull split ~0.001 ( 10-07 23:40 log ) > the creep's 0.0005 = server stuck ( xy + vz zeroed ).
		   ponytail: axial only, a slant creep stop at ~0.002 would need its own lip floor */
		if ( std::fminf( std::fabsf( n.m_x ), std::fabsf( n.m_y ) ) > 1e-3f )
			return false;
		const float half_g = g_convars.float_or( HASH_BT( "sv_gravity" ), 800.f ) * dt * 0.5f;
		const c_vector v   = g_ctx.m_local->get_velocity( );
		/* engine order like route_pj_creep's ticks_to: half gravity, move, half gravity; lands only at vz <= 140 */
		float z_lo          = o.m_z;
		const auto ticks_to = [ & ]( float at ) {
			float z = o.m_z, vz = v.m_z;
			int hit = -1;
			for ( int i = 1; i <= k_pj_ticks; ++i ) {
				vz -= half_g;
				z += vz * dt;
				z_lo = std::min( z_lo, z );
				if ( hit < 0 && vz <= 140.f && z <= at )
					hit = i;
				vz -= half_g;
			}
			return hit;
		};
		ticks_to( -FLT_MAX ); /* fills z_lo: lowest feet in the window */
		const c_vector down( 0.f, 0.f, std::min( z_lo - o.m_z, 0.f ) - k_pj_catch );
		c_base_entity* const local = g_ctx.m_local;
		c_trace_filter flt( [ local ]( c_base_entity* e, int ) { return aa_hits( local, e ); } );
		const auto sweep = [ & ]( float off, trace_t& t ) {
			const c_vector p = o - n * ( gap - off );
			ray_t r( p, p + down, mins, maxs );
			g_interfaces.m_engine_trace->trace_ray( r, mask_playersolid, &flt, &t );
			return !t.m_start_solid && t.m_fraction < 1.f && t.m_plane.m_normal.m_z >= 0.7f;
		};
		trace_t in, out;
		/* k_creep_gap = the creep's worst stop ( 3/4 steps end in 0.000125 .. 0.0005 ): a lip under that is never landed */
		if ( !sweep( n_route::k_creep_gap, in ) )
			return false;
		top = in.m_end.m_z;
		/* a floor the parked hull also lands = plain ledge, the old pushes take it */
		if ( sweep( 0.03125f, out ) && out.m_end.m_z > top - 0.05f )
			return false;
		if ( out.m_start_solid )
			return false;
		ticks = ticks_to( top + k_pj_catch );
		return ticks > 0;
	}

	/* pj miss witness ( debug log only ): your airborne feet path; on landing next to a face, a lip ABOVE the landing that a hull
	   k_creep_gap off lands and a 0.03125 one misses = a brush pj you fell past. gap = your hull off the face the tick feet crossed
	   its catch height ( park = hit late, far = never reached the face ). skin lips ( props, vphysics near miss ) never hit a sweep */
	constexpr int k_pj_hist = 96;
	c_vector s_pj_hist[ k_pj_hist ];
	int s_pj_hist_n     = 0, s_pj_hist_tick = -1;
	bool s_pj_seen      = false; /* a pj creep was SENT this airtime ( the guard can revert it ) */
	bool s_pj_tick      = false; /* the creep ran this auto_align call */
	float s_pj_log_top  = -1e9f; /* last `AA: pj top=` logged, one line per top per airtime */

	void aa_pj_witness( c_base_entity* local )
	{
		const bool gnd   = ( local->get_flags( ) & e_flags::fl_onground ) != 0;
		const c_vector o = local->get_origin( );
		if ( !gnd && local->get_move_type( ) == e_move_types::move_type_walk ) {
			if ( s_pj_hist_n == k_pj_hist ) {
				std::copy( s_pj_hist + 1, s_pj_hist + k_pj_hist, s_pj_hist );
				--s_pj_hist_n;
			}
			s_pj_hist[ s_pj_hist_n++ ] = o;
			return;
		}
		const int hist_n = s_pj_hist_n;
		const bool seen  = s_pj_seen;
		s_pj_hist_n      = 0;
		s_pj_seen        = false;
		s_pj_log_top     = -1e9f;
		const auto col   = local->get_collideable( );
		if ( !gnd || hist_n < 3 || !col )
			return;
		const c_vector mins = col->get_obb_mins( ), maxs = col->get_obb_maxs( );
		n_tb::c_trace_filter_tb_world_props wfil( local );
		trace_t wall;
		float best = 2.f;
		for ( int i = 0; i < 8; ++i ) {
			const float a = static_cast< float >( i ) * 0.78539816f;
			trace_t t;
			ray_t r( o, c_vector( o.m_x + std::cosf( a ), o.m_y + std::sinf( a ), o.m_z ), mins, maxs );
			g_interfaces.m_engine_trace->trace_ray( r, mask_playersolid, &wfil, &t );
			if ( !t.m_start_solid && t.m_fraction < best && t.m_plane.m_normal.m_z == 0.f && !aa_prop( t ) ) {
				best = t.m_fraction;
				wall = t;
			}
		}
		if ( best >= 1.f )
			return;
		const c_vector n  = wall.m_plane.m_normal;
		const float pd    = n_tb::hull_plane_dist( wall, mins, maxs );
		const float sup   = std::fabsf( n.m_x ) * maxs.m_x + std::fabsf( n.m_y ) * maxs.m_y;
		const auto gap_at = [ & ]( const c_vector& p ) { return p.m_x * n.m_x + p.m_y * n.m_y - pd - sup; };
		float apex        = o.m_z;
		for ( int i = 0; i < hist_n; ++i )
			apex = std::max( apex, s_pj_hist[ i ].m_z );
		apex           = std::min( apex, o.m_z + 128.f );
		const float g0 = gap_at( o );
		c_trace_filter flt( [ local ]( c_base_entity* e, int ) { return aa_hits( local, e ); } );
		/* the landing column, apex down to just over the feet you landed with: only tops you fell past */
		const auto sweep = [ & ]( float off, trace_t& t ) {
			c_vector p = o - n * ( g0 - off );
			p.m_z      = apex;
			ray_t r( p, c_vector( p.m_x, p.m_y, o.m_z + 0.25f ), mins, maxs );
			g_interfaces.m_engine_trace->trace_ray( r, mask_playersolid, &flt, &t );
			return !t.m_start_solid && t.m_fraction < 1.f && t.m_plane.m_normal.m_z >= 0.7f;
		};
		trace_t tin, tout;
		if ( apex < o.m_z + 2.f || !sweep( n_route::k_creep_gap, tin ) )
			return;
		const float top = tin.m_end.m_z;
		if ( sweep( k_aa_eps, tout ) && tout.m_end.m_z > top - 0.05f )
			return; /* plain ledge: a parked hull lands it too */
		float lo = n_route::k_creep_gap, hi = k_aa_eps;
		for ( int i = 0; i < 8; ++i ) {
			const float mid = 0.5f * ( lo + hi );
			trace_t t;
			( sweep( mid, t ) && std::fabsf( t.m_end.m_z - top ) < 0.05f ? lo : hi ) = mid;
		}
		/* last falling crossing of the catch height ( feet <= top + 2 ) before the landing, the landing START itself included ( a
		   fast fall goes air -> ground in one tick ) */
		float g_at = -1.f;
		for ( int i = 1; i <= hist_n; ++i ) {
			const c_vector& p = i < hist_n ? s_pj_hist[ i ] : o;
			if ( s_pj_hist[ i - 1 ].m_z >= top + 2.f && p.m_z < top + 2.f )
				g_at = gap_at( p );
		}
		const char* why = g_at < 0.f ? "nocross" : g_at < lo ? "inside" : std::fabsf( g_at - k_aa_eps ) < 0.002f ? "park" : g_at < 0.05f ? "near" : "far";
		botox_dbg_log( "AA: pj passed top=%.4f lip=%.5f gap=%.5f %s n=%.2f %.2f slant=%d style=%d creep=%d land=%.3f", top, lo, g_at, why, n.m_x, n.m_y,
		               aa_slanted( n ) ? 1 : 0, GET_VARIABLE( g_variables.m_auto_align_type, int ), seen ? 1 : 0, o.m_z );
	}

	/* air stuck = TryPlayerMove zeroed the move ( allFraction 0, 3+ planes, crease reversal, end-pos stuck box: gamemovement.cpp
	   TryPlayerMove ) = xy 0, and FinishGravity's half step makes vz read as a pin. a corner wedged in a prop / slanted face.
	   our move does it this tick or held one more where the cmd we got doesn't = the cmd we got back. both styles */
	bool aa_guard( c_user_cmd* cmd, const c_user_cmd& got )
	{
		if ( cmd->m_forward_move == got.m_forward_move && cmd->m_side_move == got.m_side_move && cmd->m_buttons == got.m_buttons )
			return false;
		c_base_entity* local = g_ctx.m_local;
		if ( !local || !g_interfaces.m_prediction )
			return false;
		const int frame = g_interfaces.m_prediction->m_commands_predicted - 1;
		/* later features read these off the last sim: hand them back as the style left them */
		const float bounds0 = g_prediction.m_bounds_max_speed, last0 = g_prediction.m_last_max_speed, real0 = g_prediction.m_real_max_speed;
		const float face0 = g_prediction.m_last_face_dz, pin0 = g_prediction.m_pin_face_dz;
		const auto stalls = [ & ]( const c_user_cmd& c ) {
			g_prediction.restore_entity_to_predicted_frame( frame );
			float bounds = g_prediction.m_real_max_speed;
			bool stuck   = false;
			for ( int t = 0; t < 2 && !stuck; ++t ) {
				c_user_cmd k                    = c;
				g_prediction.m_bounds_max_speed = bounds;
				g_prediction.begin( local, &k );
				g_prediction.end( local );
				bounds = g_prediction.m_last_max_speed;
				if ( local->get_move_type( ) != e_move_types::move_type_walk || ( local->get_flags( ) & e_flags::fl_onground ) )
					break;
				/* vz too: a slow creep / park / corner crease is xy < 1 with a live vz, a wedge is the pin */
				const c_vector v = local->get_velocity( );
				stuck            = v.length_2d( ) < 1.f && g_prediction.is_target_predict_z_velocity( v.m_z );
			}
			g_prediction.m_bounds_max_speed = 0.f;
			return stuck;
		};
		const bool back = stalls( *cmd ) && !stalls( got );
		g_prediction.restore_entity_to_predicted_frame( frame );
		n_tb::s_pred_dirty              = true;
		g_prediction.m_bounds_max_speed = bounds0;
		g_prediction.m_last_max_speed   = last0;
		g_prediction.m_real_max_speed   = real0;
		g_prediction.m_last_face_dz     = face0;
		g_prediction.m_pin_face_dz      = pin0;
		if ( back ) {
			cmd->m_forward_move = got.m_forward_move;
			cmd->m_side_move    = got.m_side_move;
			cmd->m_buttons      = got.m_buttons;
		}
		return back;
	}
}

bool player_passable( c_base_entity* local, c_base_entity* e ) { return aa_player_passable( local, e ); }

/* end of create_move: a later feature ( fireman / wc ... ) rewrote our park = no server verdict, never grow the margin off it.
   10-07 20:18 log: every repeat refusal sat on a WC STOMP@fire_man, margin 2 -> 32 = park dead on that wall */
/* movement PRE right after its predicted frame restore = the START this cmd runs from ( create_move end can hold an edgebug probe's
   end: a probe that landed read as a landing mid-air, 11-16 critic ). debug log only: pj verdict + witness */
void auto_align_pj_witness( )
{
	c_base_entity* local = g_ctx.m_local;
	const int tick       = g_interfaces.m_global_vars_base ? g_interfaces.m_global_vars_base->m_tick_count : 0;
	const bool on        = local && local->is_alive( ) && GET_VARIABLE( g_variables.m_auto_align, bool ) && GET_VARIABLE( g_variables.m_debug_log, bool );
	/* a skipped tick ( dead, ladder, an early out before PRE's restore ) = a new airtime, never old history */
	if ( !on || tick - s_pj_hist_tick > 2 ) {
		s_pj_hist_n = 0;
		s_pj_seen   = false;
	}
	s_pj_hist_tick = tick;
	if ( !on )
		return;
	/* pj verdict: grounded on the top = caught, fell 2.5u past it = missed */
	if ( s_pj_armed ) {
		const bool gnd = ( local->get_flags( ) & e_flags::fl_onground ) != 0;
		const float z  = local->get_origin( ).m_z;
		if ( gnd || z < s_pj_top - 2.5f ) {
			botox_dbg_log( "AA: pj %s top=%.4f z=%.4f", gnd && std::fabsf( z - s_pj_top ) < 0.5f ? "landed" : "missed", s_pj_top, z );
			s_pj_armed = false;
		}
	}
	aa_pj_witness( local );
}

void n_movement::impl_t::auto_align_sent( const c_user_cmd* cmd )
{
	if ( g_ctx.m_local && ( g_ctx.m_local->get_flags( ) & e_flags::fl_onground ) )
		s_park_off = false;
	if ( !cmd || s_park_cmd != cmd->m_command_number )
		return;
	float x, y;
	aa_world_wish( *cmd, x, y );
	if ( std::fabsf( x - s_park_wx ) + std::fabsf( y - s_park_wy ) > 1e-3f ) {
		s_park_cmd = -1;
		aa_outs[ aa_out_stomp ]++;
	}
}

/* ps miss witness ( debug log only, botox style ): a falling START touching an axial or slanted face ( gap 0 .. 1.3 eps ) whose sent cmd
   did not pin = one `AA: miss` line, START exact like `TB:` ( tools/tb_starts.py -> <map>_aamiss.txt -> tb2_lab TB_STARTS probe ).
   verdict = the NEXT call's predicted START ( surf pin = vz on target, xy >= 1 ): warm cache / key branch / key_wins / guard all count */
namespace
{
	trace_t s_aa_wall{ };
	bool s_aa_wall_ok = false;
	int s_aa_miss_lines = 0, s_aa_miss_tick = -100;
	char s_aa_miss_line[ 384 ]{ };
	constexpr const char* k_aa_out_names[ ] = { "near", "face", "away", "angle", "pin", "touch", "miss", "fine", "park", "unstick", "keep",
	                                            "tb", "stomp", "poff", "slant", "lip", "pj", "prop", "guard" };
	static_assert( sizeof( k_aa_out_names ) / sizeof( k_aa_out_names[ 0 ] ) == aa_out_count, "e_aa_out names" );
}

bool aa_wedge_risk = false;
int aa_sent_cmd     = -1;
float aa_sent_fwd = 0.f, aa_sent_side = 0.f;
bool aa_seek_tick = false;

/* edge_surf.cpp: an edge surf feet approach owned the last cmd */
bool edge_surf_latched( const c_user_cmd* cmd );
extern bool g_air_align_aa_off;
extern bool g_air_align_tb;

void n_movement::impl_t::auto_align( c_user_cmd* cmd )
{
	const c_user_cmd got = *cmd;
	aa_wedge_risk        = false;
	s_pj_tick            = false;
	aa_seek_tick         = false;
	/* edge surf runs its own align on the ledge it owns ( arrival gap in ulps ): a flush park / pin search / bounce here only moves it */
	/* air align owns an approach not parked yet ( or a pj, parked inside the lip ): a creep / contact seek / flush push here shoves it into a
	   1/32 wall hit ( log 11-18: pj w=192 at gap 0.40, sill closing 84 at gap 0.038 ) */
	if ( g_air_align_aa_off ) {
		wall_detected = false;
		aa_flush_drop( );
		return;
	}
	if ( edge_surf_latched( cmd ) ) {
		wall_detected = false;
		aa_flush_drop( );
		return;
	}
	const bool witness = GET_VARIABLE( g_variables.m_debug_log, bool ) && g_ctx.m_local && g_ctx.m_local->get_collideable( );
	int outs0[ aa_out_count ];
	c_vector o0{ }, v0{ };
	int duck0 = 0;
	if ( witness ) {
		std::copy( aa_outs, aa_outs + aa_out_count, outs0 );
		o0    = g_ctx.m_local->get_abs_origin( );
		v0    = g_ctx.m_local->get_velocity( );
		duck0 = ( g_ctx.m_local->get_flags( ) & e_flags::fl_ducking ) ? 1 : 0;
		/* last call's pending line: this START rides = it pinned, else it missed. a skipped tick ( ground: the caller never calls us
		   there ) = it missed + a new airtime */
		const int tick   = g_interfaces.m_global_vars_base->m_tick_count;
		const bool fresh = tick - s_aa_miss_tick == 1 || tick == s_aa_miss_tick;
		if ( s_aa_miss_line[ 0 ] && !( fresh && g_prediction.is_target_predict_z_velocity( v0.m_z ) && v0.length_2d( ) >= 1.f ) ) {
			++s_aa_miss_lines;
			botox_dbg_log( "%s", s_aa_miss_line );
		}
		s_aa_miss_line[ 0 ] = 0;
		if ( !fresh )
			s_aa_miss_lines = 0;
		s_aa_miss_tick = tick;
	}
	s_aa_wall_ok = false;
	if ( GET_VARIABLE( g_variables.m_auto_align_type, int ) == 1 ) {
		wall_detected = false;
		auto_align_lumia( cmd );
	} else if ( GET_VARIABLE( g_variables.m_auto_align_type, int ) == 2 ) {
		wall_detected = false;
		auto_align_grimoire( cmd );
	} else
		auto_align_botox( cmd );
	/* square wall, no prop = no wedge: native behaviour, no extra sims. reverted = never sent: no park / pj verdict / pj count off it */
	bool kept = true;
	if ( aa_wedge_risk && aa_guard( cmd, got ) ) {
		kept = false;
		aa_outs[ aa_out_guard ]++;
		aa_flush_drop( );
		s_pj_armed = false;
		if ( s_pj_tick )
			aa_outs[ aa_out_pj ]--;
	} else if ( s_pj_tick )
		s_pj_seen = true;
	/* pj creep can be 0 / 0 ( parked under k_creep_gap ): marked by what ran, not by a changed cmd */
	if ( kept && ( s_pj_tick || aa_seek_tick ) )
		aa_sent_cmd = cmd->m_command_number, aa_sent_fwd = cmd->m_forward_move, aa_sent_side = cmd->m_side_move;
	if ( witness && s_aa_wall_ok && s_aa_miss_lines < 32 && v0.m_z + g_prediction.get_engine_target_predict_z_velocity( ) < 0.f ) {
		const auto col    = g_ctx.m_local->get_collideable( );
		const c_vector& n = s_aa_wall.m_plane.m_normal;
		const c_vector mx = col->get_obb_maxs( );
		const float gap   = o0.m_x * n.m_x + o0.m_y * n.m_y - n_tb::hull_plane_dist( s_aa_wall, col->get_obb_mins( ), mx ) -
		                  ( std::fabsf( n.m_x ) * mx.m_x + std::fabsf( n.m_y ) * mx.m_y );
		if ( gap >= 0.f && gap <= k_aa_touch && aa_outs[ aa_out_tb ] == outs0[ aa_out_tb ] ) {
			/* why = the path auto align took ( first counter that rose, prop / slant are tags ) */
			const char* why = "none";
			for ( int i = 0; i < aa_out_count; ++i )
				if ( aa_outs[ i ] > outs0[ i ] && i != aa_out_prop && i != aa_out_slant ) {
					why = k_aa_out_names[ i ];
					break;
				}
			std::snprintf( s_aa_miss_line, sizeof( s_aa_miss_line ),
			               "AA: miss why=%s kept=%d gap=%.6f n=%.4f %.4f slant=%d prop=%d duck=%d ud=%d keys=%d org=%.7f,%.7f,%.7f vel=%.6f,%.6f vz=%.4f", why,
			               kept ? 1 : 0, gap, n.m_x, n.m_y, aa_slanted( n ) ? 1 : 0, aa_outs[ aa_out_prop ] > outs0[ aa_out_prop ] ? 1 : 0, duck0,
			               ( got.m_buttons & in_duck ) ? 1 : 0, got.m_buttons & k_aa_keys, o0.m_x, o0.m_y, o0.m_z, v0.m_x, v0.m_y, v0.m_z );
		}
	}
}

void n_movement::impl_t::auto_align_botox( c_user_cmd* cmd )
{
	wall_detected = false;

	if ( !g_ctx.m_local || !g_ctx.m_local->is_alive( ) )
		return;

	const auto move_type = g_ctx.m_local->get_move_type( );
	if ( move_type == e_move_types::move_type_ladder || move_type == e_move_types::move_type_noclip )
		return;

	if ( m_fireman_data.is_ladder )
		return;

	if ( g_ctx.m_local->get_flags( ) & e_flags::fl_onground )
		return;

	if ( g_input.check_input( &GET_VARIABLE( g_variables.m_ladder_bug_key, key_bind_t ) ) )
		return;

	if ( as_key( ) && ( g_air_stuck_owns_cmd || g_air_stuck_holding || g_air_stuck_owned_prev_tick ) )
		return;

	const auto col = g_ctx.m_local->get_collideable( );
	if ( !col )
		return;

	const float max_radians  = 3.14159265358979323846f * 2.f;
	const float step         = max_radians / 16.f;
	const c_vector start_pos = g_ctx.m_local->get_abs_origin( );
	const auto mins          = col->get_obb_mins( );
	const auto maxs          = col->get_obb_maxs( );
	/* what ProcessMovement hits: world-only skipped props + brush ents ( vz walk read open air, ref-trace-world-only-skips-props ) */
	n_tb::c_trace_filter_tb_world_props fil( g_ctx.m_local );

	static float start_circle = 0.f;
	static float warm_fwd = 0.f, warm_side = 0.f;
	static int warm_tick = -1;

	int aa_sims                  = 0;
	constexpr int AA_MAX_PREDICTIONS = 24;
	n_tick::c_sim_budget aa_budget;
	aa_budget.start( 0.25f, 0.f, n_tick::search_aa );
	const auto aa_spent = [ & ]( ) { return aa_sims >= AA_MAX_PREDICTIONS || aa_budget.expired( ); };
	trace_t trace;
	c_vector save_start_pos{ };
	float saved_cos = 0.f;
	float saved_sin = 0.f;

	{
		c_vector near_mins = mins, near_maxs = maxs;
		near_mins.m_x -= 1.f; near_mins.m_y -= 1.f;
		near_maxs.m_x += 1.f; near_maxs.m_y += 1.f;
		trace_t near_trace;
		ray_t near_ray( start_pos, start_pos, near_mins, near_maxs );
		g_interfaces.m_engine_trace->trace_ray( near_ray, mask_playersolid, &fil, &near_trace );
		if ( !near_trace.did_hit( ) ) {
			start_circle = 0.f;
			warm_tick    = -1;
			aa_flush_drop( );
			aa_outs[ aa_out_near ]++;
			return;
		}
	}

	/* all 16 from last tick's wall angle, wrapping: a corner's lower angle used to cost a tick + the warm move. first brush wall wins
	   ( a prop is never the wall, like the old world-only scan ), no early out: a prop face anywhere in the ring = wedge risk */
	bool prop_near     = false;
	const float circle0 = start_circle; /* the loop moves start_circle on a hit, rays walk off the copy */
	for ( int s = 0; s < 16; s++ ) {
		const float a  = std::fmod( circle0 + step * static_cast< float >( s ), max_radians );
		const float ca = std::cosf( a );
		const float sa = std::sinf( a );
		trace_t tr;
		ray_t ray( start_pos, c_vector( start_pos.m_x + ca, start_pos.m_y + sa, start_pos.m_z ), mins, maxs );
		g_interfaces.m_engine_trace->trace_ray( ray, mask_playersolid, &fil, &tr );
		if ( tr.m_fraction == 1.f )
			continue;
		if ( aa_prop( tr ) ) {
			prop_near |= tr.m_start_solid || std::fabsf( tr.m_plane.m_normal.m_z ) < 0.7f;
			continue;
		}
		/* startsolid = zero normal ( a door closing on you ), no wall direction */
		if ( !wall_detected && !tr.m_start_solid && tr.m_plane.m_normal.m_z == 0.f ) {
			wall_detected  = true;
			trace          = tr;
			start_circle   = a;
			save_start_pos = start_pos;
			saved_cos      = ca * 64.f;
			saved_sin      = sa * 64.f;
		}
	}

	if ( prop_near )
		aa_outs[ aa_out_prop ]++;
	s_aa_wall_ok = wall_detected;
	s_aa_wall    = trace;

	if ( !wall_detected ) {
		start_circle = 0.f;
		warm_tick    = -1;
		aa_flush_drop( );
		aa_outs[ aa_out_face ]++;
		return;
	}
	/* ponytail: tb filter has no ShouldCollide, a walk-through debris prop also counts. costs only guard sims */
	aa_wedge_risk = prop_near || aa_slanted( trace.m_plane.m_normal );

	/* tb key held: tb's ladder / park run after us with flips + lookahead. lab 4 maps x 64/128: our pushes under tb cost
	   inferno64 rides 749 -> 668, hands off = tb alone everywhere. wall_detected stays set for pixel_surf */
	if ( ( GET_VARIABLE( g_variables.m_texture_bug, bool ) && g_input.check_input( &GET_VARIABLE( g_variables.m_texture_bug_key, key_bind_t ) ) ) ||
	     g_air_align_tb ) {
		warm_tick = -1;
		aa_flush_drop( );
		aa_outs[ aa_out_tb ]++;
		return;
	}

	if ( steering_away_from_wall( cmd, trace.m_plane.m_normal, m_user_forward_move, m_user_side_move, 0.3f ) ) {
		start_circle = 0.f;
		aa_outs[ aa_out_away ]++;
		return;
	}

	bool angle_check      = false;
	const c_vector angles = { trace.m_plane.m_normal.m_x * -0.005f, trace.m_plane.m_normal.m_y * -0.005f, 0.f };
	const c_vector end_pos2 = start_pos + angles;
	trace_t trace228;
	ray_t ray228( start_pos, end_pos2, mins, maxs );
	g_interfaces.m_engine_trace->trace_ray( ray228, mask_playersolid, &fil, &trace228 );

	if ( trace228.m_fraction == 1.f ) {
		c_angle to_wall = angles.to_angle2( );
		to_wall.normalize( );
		c_vector velo = g_ctx.m_local->get_velocity( );
		velo.m_z      = 0.f;

		if ( velo.length_2d( ) > 0.f ) {
			c_angle velo_ang = velo.to_angle2( );
			c_angle delta    = velo_ang - to_wall;
			delta.normalize( );
			if ( std::fabsf( delta.m_y ) > 92.5f )
				angle_check = true;
		}
	}

	if ( angle_check ) {
		aa_outs[ aa_out_angle ]++;
		return;
	}

	/* ebanat 0x117481: a 15 / 30 push that carries you over the top in 3 ticks ( > 5u past the plane, rising > 2u ) = your keys, no align.
	   sims only if free flight gets there: 3 ticks rise < 3 ipt ( vz + 2 bz ipt ), into the wall < 3 ipt ( max( v_in, air wish cap ) + b_in )
	   ( base velocity: trigger_push / conveyor, xy rides along each move, z feeds vz ) */
	{
		static auto sv_air_max_wishspeed = g_interfaces.m_convar->find_var( "sv_air_max_wishspeed" );
		const float ipt   = g_interfaces.m_global_vars_base ? g_interfaces.m_global_vars_base->m_interval_per_tick : 0.f;
		const float cap   = sv_air_max_wishspeed ? sv_air_max_wishspeed->get_float( ) : 30.f;
		const c_vector& n = trace.m_plane.m_normal;
		const c_vector v  = g_ctx.m_local->get_velocity( );
		const c_vector b  = g_ctx.m_local->get_base_velocity( );
		const float v_in  = -( v.m_x * n.m_x + v.m_y * n.m_y );
		const float b_in  = -( b.m_x * n.m_x + b.m_y * n.m_y );
		if ( ipt > 0.f && 3.f * ipt * ( v.m_z + 2.f * ipt * std::max( b.m_z, 0.f ) ) > 2.f && 3.f * ipt * ( std::max( v_in, cap ) + std::max( b_in, 0.f ) ) > 5.f ) {
			const int frame = g_interfaces.m_prediction->m_commands_predicted - 1;
			const float rot = std::atan2f( -n.m_y, -n.m_x ) - deg2rad( cmd->m_view_point.m_y );
			bool over       = false;
			for ( float push = 15.f; push < 45.f && !over && !aa_budget.expired( ); push += 15.f ) {
				g_prediction.restore_entity_to_predicted_frame( frame );
				const c_vector from = g_ctx.m_local->get_abs_origin( );
				c_user_cmd c        = *cmd;
				c.m_forward_move    = std::cosf( rot ) * push;
				c.m_side_move       = -std::sinf( rot ) * push;
				float bounds        = g_prediction.m_real_max_speed;
				for ( int t = 0; t < 3; t++ ) {
					g_prediction.m_bounds_max_speed = bounds;
					g_prediction.begin( g_ctx.m_local, &c );
					g_prediction.end( g_ctx.m_local );
					bounds = g_prediction.m_last_max_speed;
				}
				aa_sims += 3;
				g_prediction.m_bounds_max_speed = 0.f;
				n_tb::s_pred_dirty              = true;
				const c_vector to = g_ctx.m_local->get_abs_origin( );
				over = ( to.m_x - from.m_x ) * n.m_x + ( to.m_y - from.m_y ) * n.m_y < -5.f && to.m_z - from.m_z > 2.f && to.m_z - trace.m_end.m_z > 1.f;
			}
			g_prediction.restore_entity_to_predicted_frame( frame );
			if ( over ) {
				warm_tick = -1;
				aa_flush_drop( );
				aa_outs[ aa_out_lip ]++;
				return;
			}
		}
	}

	static int fail_tick = -1;
	static c_vector fail_normal{ };

	/* pixel jump ahead: creep inside the lip ( no hit = no 0.03125 park ), no pin hunt: the seam surf over its top is the miss.
	   already riding a pixelsurf = yours */
	if ( GET_VARIABLE( g_variables.m_auto_align_pixel_jump, bool ) && !g_prediction.is_target_predict_z_velocity( g_prediction.backup_data.m_velocity.m_z ) ) {
		float pj_gap = 0.f, pj_top = 0.f;
		int pj_ticks = -1;
		if ( aa_pj_lip( trace, start_pos, mins, maxs, pj_gap, pj_top, pj_ticks ) ) {
			const float w = n_route::creep_wish( cmd, trace.m_plane.m_normal, std::max( pj_gap, 0.f ) );
			if ( GET_VARIABLE( g_variables.m_debug_log, bool ) && std::fabsf( pj_top - s_pj_log_top ) > 0.01f ) {
				s_pj_log_top = pj_top;
				botox_dbg_log( "AA: pj top=%.4f gap=%.5f catch in %d w=%.3f n=%.2f %.2f", pj_top, pj_gap, pj_ticks, w, trace.m_plane.m_normal.m_x,
				               trace.m_plane.m_normal.m_y );
			}
			s_pj_armed = s_pj_tick = true;
			s_pj_top   = pj_top;
			warm_tick = fail_tick = -1;
			aa_flush_drop( );
			aa_outs[ aa_out_pj ]++;
			return;
		}
	}

	aa_flush_t flush;
	const bool flush_on = flush.init( cmd, trace.m_plane.m_normal, n_tb::hull_plane_dist( trace, mins, maxs ), maxs, aa_budget );
	/* your own move already rides ( tb act R ): keep it and its speed */
	if ( flush_on && flush.user_pins ) {
		warm_tick = fail_tick = -1;
		aa_outs[ aa_out_pin ]++;
		return;
	}
	if ( flush_on && flush.fine( cmd ) ) {
		warm_tick = fail_tick = -1;
		aa_outs[ aa_out_fine ]++;
		return;
	}
	if ( flush.sims )
		g_prediction.restore_entity_to_predicted_frame( g_interfaces.m_prediction->m_commands_predicted - 1 );

	/* one full search per 1/64 s: at 128 re-use last ACCEPTED move for one tick ( warm_tick set on
	   success only ). ticks( 1 ) == 1 at 64 = never skips there. */
	if ( const int search_gap = n_tick::ticks( 1 ); search_gap > 1 && warm_tick >= 0 &&
	     g_interfaces.m_global_vars_base->m_tick_count - warm_tick < search_gap && ( warm_fwd != 0.f || warm_side != 0.f ) ) {
		cmd->m_forward_move = warm_fwd;
		cmd->m_side_move    = warm_side;
		return;
	}

	c_angle wall_angle = angles.to_angle2( );
	wall_angle.normalize( );

	const c_vector lb_start( save_start_pos.m_x, save_start_pos.m_y, trace.m_end.m_z );
	const c_vector end_pos2_lb = lb_start + c_vector( saved_cos, saved_sin, 0.f );
	const float rotation       = deg2rad( wall_angle.m_y - cmd->m_view_point.m_y );
	const float cos_rot        = std::cosf( rotation );
	const float sin_rot        = std::sinf( rotation );
	bool detect                = false;

	trace_t trace_2;
	ray_t ray_2( lb_start, end_pos2_lb );
	g_interfaces.m_engine_trace->trace_ray( ray_2, mask_playersolid, &fil, &trace_2 );

	auto aligned_now = [ & ]( ) {
		if ( g_ctx.m_local->get_flags( ) & e_flags::fl_onground || g_ctx.m_local->get_move_type( ) == e_move_types::move_type_ladder )
			return false;
		/* xy < 1 = stuck on the wall, not a surf */
		return g_prediction.is_target_predict_z_velocity( g_ctx.m_local->get_velocity( ).m_z ) && g_ctx.m_local->get_velocity( ).length_2d( ) >= 1.f;
	};

	const float engine_ipt = g_interfaces.m_global_vars_base ? g_interfaces.m_global_vars_base->m_interval_per_tick : 0.f;
	bool vz_reachable      = true;
	if ( engine_ipt > 0.f ) {
		const c_vector vel = g_ctx.m_local->get_velocity( );
		const float move_vz = vel.m_z + g_prediction.get_engine_target_predict_z_velocity( );
		c_vector disp( vel.m_x * engine_ipt - trace.m_plane.m_normal.m_x * 0.5f,
		               vel.m_y * engine_ipt - trace.m_plane.m_normal.m_y * 0.5f,
		               move_vz * engine_ipt + ( move_vz > 0.f ? 2.f : -2.f ) );
		c_vector pos = start_pos;
		vz_reachable = false;

		for ( int bump = 0; bump < 3; bump++ ) {
			trace_t sweep;
			ray_t sweep_ray( pos, pos + disp, mins, maxs );
			g_interfaces.m_engine_trace->trace_ray( sweep_ray, mask_playersolid, &fil, &sweep );

			if ( sweep.m_start_solid || sweep.m_all_solid ) {
				vz_reachable = true;
				break;
			}
			if ( !sweep.did_hit( ) )
				break;
			if ( sweep.m_plane.m_normal.m_z != 0.f ) {
				vz_reachable = true;
				break;
			}

			pos                = sweep.m_end;
			c_vector left      = disp * ( 1.f - sweep.m_fraction );
			const float backoff = left.dot_product( sweep.m_plane.m_normal );
			left               = left - sweep.m_plane.m_normal * backoff;
			if ( left.length( ) < 0.03f )
				break;
			disp = left;
		}
	}

	/* fail cache ( 128 only ): same wall one tick later fails the same way, so reproduce the failed
	   output ( align loop leaves multiplier 90's push, contact loop writes nothing ). never while pinned. */
	bool fail_skip = false;
	if ( const int fail_gap = n_tick::ticks( 1 ); fail_gap > 1 && fail_tick >= 0 &&
	     !g_prediction.is_target_predict_z_velocity( g_prediction.backup_data.m_velocity.m_z ) &&
	     g_interfaces.m_global_vars_base->m_tick_count - fail_tick < fail_gap &&
	     fail_normal.dot_product( trace.m_plane.m_normal ) > 0.999f ) {
		fail_skip = true;
		aa_fail_skips++;
	}

	if ( !vz_reachable || fail_skip ) {
		/* = what a failed align loop leaves in cmd; skipping sims must not change the cmd. */
		cmd->m_forward_move = cos_rot * 90.f;
		cmd->m_side_move    = -sin_rot * 90.f;
		warm_tick           = -1;
		if ( !vz_reachable )
			aa_gate_skips++;
	} else if ( warm_tick >= 0 && g_interfaces.m_global_vars_base->m_tick_count - warm_tick <= 2 &&
	     ( warm_fwd != 0.f || warm_side != 0.f ) ) {
		g_prediction.restore_entity_to_predicted_frame( g_interfaces.m_prediction->m_commands_predicted - 1 );
		cmd->m_forward_move = warm_fwd;
		cmd->m_side_move    = warm_side;
		g_prediction.begin( g_ctx.m_local, cmd );
		g_prediction.end( g_ctx.m_local );
		aa_sims++;
		if ( aligned_now( ) ) {
			warm_tick = g_interfaces.m_global_vars_base->m_tick_count;
			detect    = true;
		}
	}

	for ( float multiplier = 10.f; vz_reachable && !fail_skip && !detect && multiplier < 100.f && !aa_budget.expired( ); multiplier += 10.f ) {
		g_prediction.restore_entity_to_predicted_frame( g_interfaces.m_prediction->m_commands_predicted - 1 );

		const float forwardmove = cos_rot * multiplier;
		const float sidemove    = -sin_rot * multiplier;
		cmd->m_forward_move     = forwardmove;
		cmd->m_side_move        = sidemove;

		g_prediction.begin( g_ctx.m_local, cmd );
		g_prediction.end( g_ctx.m_local );
		aa_sims++;

		if ( aligned_now( ) ) {
			cmd->m_forward_move = forwardmove;
			cmd->m_side_move    = sidemove;
			warm_fwd            = forwardmove;
			warm_side           = sidemove;
			warm_tick           = g_interfaces.m_global_vars_base->m_tick_count;
			detect              = true;
			break;
		}
	}

	/* no coarse pin: 1 ulp park ( or step off a dead stop ) instead of the hard-hit contact push; already flush and neither = your
	   move, the contact push would only slam the hull back to 0.03125. lab 4 maps in aa_check.py */
	if ( flush_on && !detect ) {
		const bool parked = flush.park( cmd );
		if ( parked || flush.unstick( cmd ) ) {
			aa_outs[ parked ? aa_out_park : aa_out_unstick ]++;
			fail_tick = -1;
			return;
		}
		g_prediction.restore_entity_to_predicted_frame( g_interfaces.m_prediction->m_commands_predicted - 1 );
		/* your move goes stuck and no step off frees it: never keep it, old path + fix_air_stucks flip */
		if ( flush.gap <= k_aa_touch && !flush.user_stuck ) {
			aa_flush_t::commit( cmd, flush.in );
			aa_outs[ aa_out_keep ]++;
			if ( !fail_skip ) {
				fail_tick   = g_interfaces.m_global_vars_base->m_tick_count;
				fail_normal = trace.m_plane.m_normal;
			}
			return;
		}
	}

	bool contact_reachable = true;
	if ( !detect && !fail_skip && engine_ipt > 0.f ) {
		const float dir_x  = saved_cos / 64.f, dir_y = saved_sin / 64.f;
		const float toward = -( dir_x * trace.m_plane.m_normal.m_x + dir_y * trace.m_plane.m_normal.m_y );
		const float gap_n  = trace.m_fraction * ( toward > 0.f ? toward : 0.f );
		const float close  = -( g_prediction.backup_data.m_velocity.m_x * trace.m_plane.m_normal.m_x +
		                        g_prediction.backup_data.m_velocity.m_y * trace.m_plane.m_normal.m_y ) * engine_ipt;
		if ( gap_n > 2.f * ( close > 0.f ? close : 0.f ) + 0.5f ) {
			contact_reachable = false;
			aa_reach_skips++;
		}
	}

	/* slanted faces too: the engine park ( 0.03125 off ) is outside every tighter lip. 11-14 log: skipping it held n -0.71 -0.71 at
	   0.03115, lips missed. stucks = aa_guard's */
	if ( !detect && contact_reachable && !fail_skip ) {
		for ( int i = 5; i >= 1 && !aa_spent( ); i-- ) {
			g_prediction.restore_entity_to_predicted_frame( g_interfaces.m_prediction->m_commands_predicted - 1 );
			const float forwardmove = cos_rot * i * 9.f;
			const float sidemove    = -sin_rot * i * 9.f;

			for ( int seph = 0; seph < 2; seph++ ) {
				c_user_cmd fakecmd     = *cmd;
				fakecmd.m_forward_move = forwardmove;
				fakecmd.m_side_move    = sidemove;
				g_prediction.begin( g_ctx.m_local, &fakecmd );
				g_prediction.end( g_ctx.m_local );
				aa_sims++;

				if ( g_ctx.m_local->get_move_type( ) == e_move_types::move_type_ladder )
					continue;

				const c_vector start_pos2 = g_ctx.m_local->get_abs_origin( );
				const c_vector end_pos3   = start_pos2 + angles;
				trace_t trace3;
				ray_t ray3( start_pos2, end_pos3, mins, maxs );
				g_interfaces.m_engine_trace->trace_ray( ray3, mask_playersolid, &fil, &trace3 );
				if ( trace3.m_fraction < 1.f ) {
					cmd->m_forward_move = forwardmove;
					cmd->m_side_move    = sidemove;
					detect              = true;
					break;
				}
			}

			if ( detect )
				break;
		}
	}

	const bool pinned = detect && g_prediction.is_target_predict_z_velocity( g_ctx.m_local->get_velocity( ).m_z );
	aa_outs[ pinned ? aa_out_pin : detect ? aa_out_touch : aa_out_miss ]++;

	/* skipped ticks don't stamp: a skip is always followed by a real search. */
	if ( !fail_skip ) {
		fail_tick   = detect ? -1 : g_interfaces.m_global_vars_base->m_tick_count;
		fail_normal = trace.m_plane.m_normal;
	}

	/* one move key held alone: a wall that key runs along = speed pin search, a key that points off the wall gets its full move back */
	float key_yaw = FLT_MAX;
	switch ( cmd->m_buttons & k_aa_keys ) {
	case in_forward: key_yaw = 0.f; break;
	case in_back: key_yaw = 180.f; break;
	case in_moveleft: key_yaw = 90.f; break;
	case in_moveright: key_yaw = -90.f; break;
	default: break;
	}

	if ( key_yaw != FLT_MAX ) {
		const int buttons_2 = cmd->m_buttons;
		/* speed s along your key ( back / left = minus axis ) */
		const auto key_move = [ & ]( const float s ) {
			if ( buttons_2 & in_forward )
				cmd->m_forward_move = s;
			if ( buttons_2 & in_back )
				cmd->m_forward_move = -s;
			if ( buttons_2 & in_moveleft )
				cmd->m_side_move = -s;
			if ( buttons_2 & in_moveright )
				cmd->m_side_move = s;
		};
		/* align left your key's axis backwards: your key wins at full speed */
		const auto key_wins = [ & ]( ) {
			if ( cmd->m_forward_move < 0.f && cmd->m_buttons & in_forward )
				cmd->m_forward_move = 450.f;
			if ( cmd->m_forward_move > 0.f && cmd->m_buttons & in_back )
				cmd->m_forward_move = -450.f;
			if ( cmd->m_side_move < 0.f && cmd->m_buttons & in_moveright )
				cmd->m_side_move = 450.f;
			if ( cmd->m_side_move > 0.f && cmd->m_buttons & in_moveleft )
				cmd->m_side_move = -450.f;
		};

		const float key_rad = deg2rad( cmd->m_view_point.m_y + key_yaw );
		const c_vector wishdir( std::cos( key_rad ) * 128.f, std::sin( key_rad ) * 128.f, 0.f );
		trace_t trace_4;
		const c_vector st( save_start_pos.m_x, save_start_pos.m_y, trace.m_end.m_z );
		ray_t ray_4( st, st + wishdir );
		g_interfaces.m_engine_trace->trace_ray( ray_4, mask_playersolid, &fil, &trace_4 );

		if ( trace_4.m_fraction < 1.f ) {
			float forwardmove_2     = cmd->m_forward_move;
			float sidemove_2        = cmd->m_side_move;
			const int i_backup_velo = static_cast< int >( g_ctx.m_local->get_velocity( ).length_2d( ) );

			if ( ( g_prediction.is_target_predict_z_velocity( g_prediction.backup_data.m_velocity.m_z ) ||
			       g_prediction.is_target_predict_z_velocity( g_ctx.m_local->get_velocity( ).m_z ) ) &&
			     g_prediction.backup_data.m_velocity.length_2d( ) != 0.f && g_ctx.m_local->get_velocity( ).length_2d( ) != 0.f ) {
				static float warm_speed    = 0.f;
				static int warm_speed_tick = -1;
				bool speed_warm            = false;
				if ( warm_speed != 0.f && g_interfaces.m_global_vars_base->m_tick_count - warm_speed_tick <= 2 ) {
					g_prediction.restore_entity_to_predicted_frame( g_interfaces.m_prediction->m_commands_predicted - 1 );
					key_move( warm_speed );
					g_prediction.begin( g_ctx.m_local, cmd );
					g_prediction.end( g_ctx.m_local );
					aa_sims++;
					if ( g_prediction.is_target_predict_z_velocity( g_ctx.m_local->get_velocity( ).m_z ) ) {
						forwardmove_2   = cmd->m_forward_move;
						sidemove_2      = cmd->m_side_move;
						warm_speed_tick = g_interfaces.m_global_vars_base->m_tick_count;
						speed_warm      = true;
					}
				}
				for ( int i = speed_warm ? 0 : 450; i > 0 && !aa_spent( ); i -= 45 ) {
					g_prediction.restore_entity_to_predicted_frame( g_interfaces.m_prediction->m_commands_predicted - 1 );
					key_move( static_cast< float >( i ) );
					g_prediction.begin( g_ctx.m_local, cmd );
					g_prediction.end( g_ctx.m_local );
					aa_sims++;
					if ( g_prediction.is_target_predict_z_velocity( g_ctx.m_local->get_velocity( ).m_z ) ) {
						forwardmove_2   = cmd->m_forward_move;
						sidemove_2      = cmd->m_side_move;
						warm_speed      = static_cast< float >( i );
						warm_speed_tick = g_interfaces.m_global_vars_base->m_tick_count;
						break;
					}
				}

				const int i_preed_velo = static_cast< int >( g_ctx.m_local->get_velocity( ).length_2d( ) );
				cmd->m_forward_move    = forwardmove_2;
				cmd->m_side_move       = sidemove_2;

				float dir_fwd[ 3 ]{ };
				float dir_side[ 3 ]{ };
				float max_speed[ 3 ]{ };
				int found = 0;

				if ( difference( static_cast< float >( i_backup_velo ), static_cast< float >( i_preed_velo ) ) < 5.f ) {
					for ( float angle = 15.f; angle < 30.f && !aa_spent( ); angle += 5.f ) {
						g_prediction.restore_entity_to_predicted_frame( g_interfaces.m_prediction->m_commands_predicted - 1 );
						const float mVel   = hypotf( g_prediction.backup_data.m_velocity.m_x, g_prediction.backup_data.m_velocity.m_y );
						const float ideal  = rad2deg( atanf( angle / mVel ) );
						c_vector dvelo     = g_ctx.m_local->get_velocity( );
						dvelo.m_z          = 0.f;
						c_angle velo_angle = dvelo.to_angle2( );
						c_angle delta      = velo_angle - c_vector( trace.m_plane.m_normal.m_x * -1.f, trace.m_plane.m_normal.m_y * -1.f, 0.f ).to_angle2( );
						delta.normalize( );
						if ( delta.m_y >= 0.f )
							wall_angle.m_y += ideal;
						else
							wall_angle.m_y -= ideal;

						const float rotation2    = deg2rad( wall_angle.m_y - cmd->m_view_point.m_y );
						const float forwardmove2 = std::cosf( rotation2 ) * 450.f;
						const float sidemove2    = -std::sinf( rotation2 ) * 450.f;
						cmd->m_forward_move      = forwardmove2;
						cmd->m_side_move         = sidemove2;

						const c_vector b_velo = g_ctx.m_local->get_velocity( );
						g_prediction.begin( g_ctx.m_local, cmd );
						g_prediction.end( g_ctx.m_local );
						aa_sims++;
						const c_vector p_velo = g_ctx.m_local->get_velocity( );

						if ( g_prediction.is_target_predict_z_velocity( b_velo.m_z ) && g_prediction.is_target_predict_z_velocity( p_velo.m_z ) &&
						     p_velo.length_2d( ) > b_velo.length_2d( ) && found < 3 ) {
							dir_fwd[ found ]   = forwardmove2;
							dir_side[ found ]  = sidemove2;
							max_speed[ found ] = p_velo.length_2d( ) - b_velo.length_2d( );
							found++;
						}
					}

					cmd->m_forward_move = forwardmove_2;
					cmd->m_side_move    = sidemove_2;

					float mxsp          = 0.f;
					int index_max_speed = -1;
					for ( int k = 0; k < found; k++ ) {
						if ( max_speed[ k ] > mxsp ) {
							index_max_speed = k;
							mxsp            = max_speed[ k ];
						}
					}
					if ( index_max_speed != -1 ) {
						cmd->m_forward_move = dir_fwd[ index_max_speed ];
						cmd->m_side_move    = dir_side[ index_max_speed ];
					}
				}
			}

			if ( difference( trace_4.m_end.m_x, trace_2.m_end.m_x ) > 1.f && difference( trace_4.m_end.m_y, trace_2.m_end.m_y ) > 1.f )
				key_wins( );
		} else
			key_wins( );
	}

	g_prediction.restore_entity_to_predicted_frame( g_interfaces.m_prediction->m_commands_predicted - 1 );

	if ( GET_VARIABLE( g_variables.m_fix_air_stucks, bool ) && !aa_spent( ) ) {
		const float inward_fwd  = cmd->m_forward_move;
		const float inward_side = cmd->m_side_move;
		if ( std::fabs( inward_fwd ) < 0.01f && std::fabs( inward_side ) < 0.01f )
			return;

		c_user_cmd test_cmd = *cmd;
		g_prediction.begin( g_ctx.m_local, &test_cmd );
		g_prediction.end( g_ctx.m_local );
		aa_sims++;
		const float inward_speed = g_ctx.m_local->get_velocity( ).length_2d( );
		g_prediction.restore_entity_to_predicted_frame( g_interfaces.m_prediction->m_commands_predicted - 1 );
		if ( inward_speed >= 1.f )
			return;

		test_cmd                = *cmd;
		test_cmd.m_forward_move = -inward_fwd;
		test_cmd.m_side_move    = -inward_side;
		g_prediction.begin( g_ctx.m_local, &test_cmd );
		g_prediction.end( g_ctx.m_local );
		aa_sims++;
		const float outward_speed = g_ctx.m_local->get_velocity( ).length_2d( );
		g_prediction.restore_entity_to_predicted_frame( g_interfaces.m_prediction->m_commands_predicted - 1 );
		if ( outward_speed > inward_speed + 0.01f ) {
			cmd->m_forward_move = -inward_fwd;
			cmd->m_side_move    = -inward_side;
		}
	}
}

bool auto_align_lumia_pixel_jump(c_user_cmd* cmd,const trace_t& wall,const c_vector& origin,const c_vector& mins,const c_vector& maxs){
    if(!GET_VARIABLE(g_variables.m_auto_align_pixel_jump,bool)||g_prediction.is_target_predict_z_velocity(g_prediction.backup_data.m_velocity.m_z))return false;
    float gap=0,top=0;int ticks=-1;
    if(!aa_pj_lip(wall,origin,mins,maxs,gap,top,ticks))return false;
    /* lumia's creep was uncounted + unlogged: the 11-15 log's lumia pj=0 proved nothing. same lines + verdict as botox */
    const float w=n_route::creep_wish(cmd,wall.m_plane.m_normal,std::max(gap,0.f));
    if(GET_VARIABLE(g_variables.m_debug_log,bool)&&std::fabsf(top-s_pj_log_top)>0.01f){
        s_pj_log_top=top;
        botox_dbg_log("AA: pj top=%.4f gap=%.5f catch in %d w=%.3f n=%.2f %.2f",top,gap,ticks,w,wall.m_plane.m_normal.m_x,wall.m_plane.m_normal.m_y);
    }
    s_pj_armed=s_pj_tick=true;s_pj_top=top;
    aa_outs[aa_out_pj]++;
    return true;
}
