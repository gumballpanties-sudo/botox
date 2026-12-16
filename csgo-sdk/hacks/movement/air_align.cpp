#include "movement_internal.h"
#include "texturebug_common.h"
#include "edgebug.h"
#include "edge_catch.h"
#include "edge_skip.h"
#include "wall_climb.h"
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <string>

using namespace n_tb;

extern void botox_dbg_log( const char* fmt, ... );
bool edge_surf_latched( const c_user_cmd* cmd );
float es_ulp( float a );
float es_hull_gap( const c_vector& o, const c_vector& n, float d, const c_vector& mins, const c_vector& maxs );
float es_max_speed( c_base_entity* local );
char edge_surf_guide( float err, float gap, float r_min, float v_old, float vxy, int kc, float authority, float turn, float reach, bool owned, float ipt,
                      float& v );

/* this cmd's move is air align's: auto strafe / strafe optimizer / jb assist / edge catch / edge skip yield, indicator lights. final stamp
   clears it if rewritten. _aa_off = auto align yields too: a pj ( its creep shoves the gap parked inside the lip ) or any approach not parked yet
   ( lumia contact seek / flush push under a closing plan = the 1/32 wall hit, log 11-18 sill ) */
bool g_air_align_owns   = false;
bool g_air_align_aa_off = false;
/* a ps point on a ledge top in radius, key down: arms edge surf ( edge_surf_armed ), its feet mode plans that pin's arrival gap in ulps */
bool g_air_align_ledge = false;
/* key down near a tb point's wall: arms texture bug ( its ulp ladder makes the pin; air align only parks 32 ulps off, no tb key = no pin ) */
bool g_air_align_tb = false;

/* "whole pixelsurf length": a ps point placed with the finder's walked length = that line, not the dot */
static bool aal_len( const points_check_t& p )
{
	return p.aa_kind == air_align_ps && p.aa_len_ok && GET_VARIABLE( g_variables.m_air_align_ps_length, bool );
}

/* to the dot, or to its ps line ( at the dot z ) */
static float aal_dist( const points_check_t& p, const c_vector& o )
{
	if ( !aal_len( p ) )
		return o.dist_to( p.pos );
	const float ax = p.aa_len_a.m_x, ay = p.aa_len_a.m_y, bx = p.aa_len_b.m_x - ax, by = p.aa_len_b.m_y - ay;
	const float l2 = bx * bx + by * by;
	const float t  = l2 > 0.f ? std::clamp( ( ( o.m_x - ax ) * bx + ( o.m_y - ay ) * by ) / l2, 0.f, 1.f ) : 0.f;
	return o.dist_to( c_vector( ax + bx * t, ay + by * t, p.pos.m_z ) );
}

/* along the wall ( n ) past the dot's face run ( never under 64u each way ), or past the ps line's ends. 0 = on it */
static float aal_along( const points_check_t& p, const c_vector& n, const float x, const float y )
{
	constexpr float k_along = 64.f;
	const float s = x * -n.m_y + y * n.m_x;
	if ( !aal_len( p ) ) {
		const float s0 = p.pos.m_x * -n.m_y + p.pos.m_y * n.m_x;
		const float a = p.aa_len_ok ? -k_along : std::min( p.aa_run_a, -k_along ), b = p.aa_len_ok ? k_along : std::max( p.aa_run_b, k_along );
		return s - std::clamp( s, s0 + a, s0 + b );
	}
	const float sa = p.aa_len_a.m_x * -n.m_y + p.aa_len_a.m_y * n.m_x, sb = p.aa_len_b.m_x * -n.m_y + p.aa_len_b.m_y * n.m_x;
	return s - std::clamp( s, std::min( sa, sb ), std::max( sa, sb ) );
}

static struct {
	int cmd     = -1;
	bool duck   = false;
	float crop  = 1.f, wx = 0.f, wy = 0.f;
} s_aal_sent;

static void aal_wish( const c_user_cmd& c, float& wx, float& wy )
{
	const float a = deg2rad( c.m_view_point.m_y );
	wx            = c.m_forward_move * std::cosf( a ) + c.m_side_move * std::sinf( a );
	wy            = c.m_forward_move * std::sinf( a ) - c.m_side_move * std::cosf( a );
}

/* finder dots sit on their face: lines 2u out -> 2u in, the plane nearest the dot wins ( a seam / lip top can start or end a face there ).
   a miss retries after 1 s ( a door / player in the way ) */
static bool aal_wall( points_check_t& p, c_base_entity* local, const bool debug )
{
	const float now = g_interfaces.m_global_vars_base->m_real_time;
	if ( p.aa_state == 1 || ( p.aa_state == 2 && now < p.aa_retry ) )
		return p.aa_state == 1;
	c_trace_filter_tb_world_props filter( local );
	float best = 0.25f;
	for ( const float dz : { 1.f, -1.f, 4.f, -4.f, 16.f, -16.f } )
		for ( int i = 0; i < 16; ++i ) {
			const float a = deg2rad( 22.5f * static_cast< float >( i ) );
			const c_vector dir( std::cosf( a ), std::sinf( a ), 0.f ), at( p.pos.m_x, p.pos.m_y, p.pos.m_z + dz );
			trace_t tr{ };
			ray_t ray( at + dir * 2.f, at - dir * 2.f );
			tb_trace( ray, mask_playersolid, &filter, &tr );
			const c_vector& tn = tr.m_plane.m_normal;
			if ( tr.m_start_solid || tr.m_fraction >= 1.f || std::fabsf( tn.m_z ) > 1e-6f || botox_is_ladder_trace( tr ) )
				continue;
			const float len = std::sqrt( tn.m_x * tn.m_x + tn.m_y * tn.m_y );
			const c_vector n( tn.m_x / len, tn.m_y / len, 0.f );
			const float d   = ( hull_plane_dist( tr, c_vector( 0.f, 0.f, 0.f ), c_vector( 0.f, 0.f, 0.f ) ) - tn.m_z * p.pos.m_z ) / len;
			const float off = std::fabsf( p.pos.m_x * n.m_x + p.pos.m_y * n.m_y - d );
			if ( off >= best )
				continue;
			best   = off;
			p.aa_n = n;
			p.aa_d = d;
		}
	p.aa_state = best < 0.25f ? 1 : 2;
	p.aa_retry = now + 1.f;
	p.aa_ledge = false;
	p.aa_run_a = p.aa_run_b = 0.f;
	if ( p.aa_state == 1 ) {
		const float zs = p.pos.m_z + p.aa_dz;
		const c_vector t( -p.aa_n.m_y, p.aa_n.m_x, 0.f );
		const auto missing = [ & ]( const float s, const float z ) {
			const c_vector at( p.pos.m_x + t.m_x * s, p.pos.m_y + t.m_y * s, z );
			trace_t tr{ };
			ray_t ray( at + p.aa_n * 2.f, at - p.aa_n * 2.f );
			tb_trace( ray, mask_playersolid, &filter, &tr );
			return tr.m_start_solid || tr.m_fraction >= 1.f || tr.m_plane.m_normal.m_x * p.aa_n.m_x + tr.m_plane.m_normal.m_y * p.aa_n.m_y < 0.9999f ||
			       std::fabsf( hull_plane_dist( tr, c_vector( 0.f, 0.f, 0.f ), c_vector( 0.f, 0.f, 0.f ) ) - p.aa_d ) > 0.25f;
		};
		/* the same face 2u over the seam = a wall; nothing / another plane there = a ledge top ( a tb rise dot is drawn up to 2.93 under its seam ) */
		p.aa_ledge = missing( 0.f, zs + 2.f );
		/* the face as it is at the dot ( under / over the seam ) walked along the wall: the trick runs its length ( lab 22 points: 87 - 100 % of it ) */
		constexpr float k_run_step = 16.f, k_run_max = 512.f;
		const bool under = missing( 0.f, zs - 0.5f ), over = missing( 0.f, zs + 0.5f );
		if ( under != over )
			for ( const float dir : { -1.f, 1.f } ) {
				float s = 0.f;
				while ( s < k_run_max && missing( dir * ( s + k_run_step ), zs - 0.5f ) == under && missing( dir * ( s + k_run_step ), zs + 0.5f ) == over )
					s += k_run_step;
				( dir < 0.f ? p.aa_run_a : p.aa_run_b ) = dir * s;
			}
	}
	if ( debug )
		botox_dbg_log( "AIRAL: wall %s pos=%.2f %.2f %.2f off=%.4f n=%.3f %.3f ledge=%d run=%.0f %.0f", p.aa_state == 1 ? "ok" : "none", p.pos.m_x, p.pos.m_y, p.pos.m_z,
		               best, p.aa_n.m_x, p.aa_n.m_y, p.aa_ledge ? 1 : 0, p.aa_run_a, p.aa_run_b );
	return p.aa_state == 1;
}

/* how far the face sticks out toward you where one hull tick sweeps ( along sa..sb, feet z_lo .. head z_hi ): + = a lip past the face plane,
   0 = the face, -1 = nothing. traced in from 0.5 off; a hull further off than a lip never touches it ( collisionutils d1 > 0 && d2 > 0 ).
   axial faces only */
static float aal_stick( const c_vector& n, const float d, const float sa, const float sb, const float z_lo, const float z_hi, c_trace_filter_tb_world_props& filter )
{
	constexpr float k_out = 0.5f;
	const bool x_wall     = std::fabsf( n.m_x ) > 0.5f;
	const float half = 0.5f * std::fabsf( sb - sa ) + 16.f, mid = 0.5f * ( sa + sb ), c_n = d + 16.f + k_out;
	const c_vector mins( x_wall ? -16.f : -half, x_wall ? -half : -16.f, 0.f ), maxs( x_wall ? 16.f : half, x_wall ? half : 16.f, z_hi - z_lo );
	const c_vector at( n.m_x * c_n - n.m_y * mid, n.m_y * c_n + n.m_x * mid, z_lo );
	trace_t tr{ };
	ray_t ray( at, at - n * ( k_out + 0.1f ), mins, maxs );
	tb_trace( ray, mask_playersolid, &filter, &tr );
	if ( tr.m_start_solid )
		return k_out;
	if ( tr.m_fraction >= 1.f )
		return -1.f;
	if ( tr.m_plane.m_normal.m_x * n.m_x + tr.m_plane.m_normal.m_y * n.m_y > 0.9999f )
		return hull_plane_dist( tr, mins, maxs ) - d;
	return tr.m_end.m_x * n.m_x + tr.m_end.m_y * n.m_y - 16.f - d - 0.03125f;
}

/* air authority per tick: CategorizePosition sets m_surfaceFriction 1, 0.25 while airborne at 0 < vz <= 140 ( vz after the start half, wc_engine
   move.cpp GM:4585 ). tick j's START vz - pin = what tick j - 1 categorized. the weakest from this tick ( f = START friction ) to the deadline */
static float aal_fric_min( float f, float vz, const float pin, const int kc )
{
	for ( int j = 0; j < kc && f > 0.25f; ++j ) {
		vz += 2.f * pin;
		if ( vz - pin > 0.f && vz - pin <= 140.f )
			f = 0.25f;
	}
	return f;
}

/* ticks before the one that crosses target: z += dt ( vz + pin ), vz += 2 pin ( Start / FinishGravity halves ). -1 = never on this arc */
static int aal_ticks_to( float z, float vz, const float pin, const float ipt, const float target, const bool rising )
{
	for ( int k = 0; k < 256; ++k ) {
		const float v1 = vz + pin, z1 = z + ipt * v1;
		if ( rising ? z < target && z1 >= target : z > target && z1 <= target )
			return k;
		if ( rising ? v1 <= 0.f : v1 < 0.f && z1 < target )
			return -1;
		z  = z1;
		vz = v1 + pin;
	}
	return -1;
}

/* CategorizePosition grounds an END whose 2u hull trace crosses the floor face, 1/32 under the standing z ( route_engine sim_categorize ) */
constexpr float k_aal_ground_band = 2.f - 1.f / 32.f;

/* a tb rise past its crossing: ticks to the next bhop's, route_engine sim_tick order. stamina bleeds at each tick's start ( a takeoff cmd adds its
   jump cost after it ), the landing tick ( END within the ground band over the standing z, no snap ) adds land cost x its START fall speed, the
   takeoff tick bleeds, then the impulse scales ( virtual START vz: ducked impulse, standing impulse + pin ). exact on purpose: U coasts to arrive
   at the deadline, an early one = in at 119 u/s before the real crossing ( twin ). ponytail: sv_jump_impulse, a jumpFactor < 1 surface rises
   slower ( route_engine measures it at one spot only ). -1 = no landing / that jump never rises past target */
static int aal_ticks_bhop( float z, float vz, const float pin, const float ipt, const float floor_z, float stam, const bool duck, const bool takeoff,
                           const float target )
{
	static auto cv_jump  = g_interfaces.m_convar->find_var( "sv_jump_impulse" );
	static auto cv_rec   = g_interfaces.m_convar->find_var( "sv_staminarecoveryrate" );
	static auto cv_land  = g_interfaces.m_convar->find_var( "sv_staminalandcost" );
	static auto cv_jcost = g_interfaces.m_convar->find_var( "sv_staminajumpcost" );
	static auto cv_max   = g_interfaces.m_convar->find_var( "sv_staminamax" );
	const float stam_max = cv_max ? cv_max->get_float( ) : 80.f;
	const int land       = aal_ticks_to( z, vz, pin, ipt, floor_z + k_aal_ground_band, false );
	if ( land < 0 )
		return -1;
	const float bleed = ( cv_rec ? cv_rec->get_float( ) : 60.f ) * ipt;
	float fall        = 0.f;
	for ( int k = 0; k <= land; ++k ) {
		stam = std::max( 0.f, stam - bleed );
		if ( k == 0 && takeoff )
			stam = std::min( stam + ( cv_jcost ? cv_jcost->get_float( ) : 0.08f ) * vz, stam_max );
		fall           = -vz;
		const float v1 = vz + pin;
		z += ipt * v1;
		vz = v1 + pin;
	}
	stam             = std::max( 0.f, std::min( stam + ( cv_land ? cv_land->get_float( ) : 0.05f ) * fall, stam_max ) - bleed );
	const float jump = cv_jump ? cv_jump->get_float( ) : 301.993377f;
	const int rise   = aal_ticks_to( std::max( z, floor_z ), ( duck ? jump : jump + pin ) * std::clamp( 1.f - stam / 100.f, 0.f, 1.f ), pin, ipt, target, true );
	return rise < 0 ? -1 : land + 1 + rise;
}

/* closing v0 turned in `up` a tick to a cruise, braked `dn` a tick: the slowest cruise ( 24 steps up to cap ) that covers r in n ticks, stopped.
   -1 = no park fits ( = the gate twin's park_cruise ) */
static float aal_park_cruise( const float r, const float v0, const int n, const float up, const float dn, const float cap, const float ipt )
{
	if ( r <= 0.f || n < 1 || up <= 0.f || dn <= 0.f )
		return -1.f;
	const float lo = std::max( v0, 0.f );
	for ( int i = 0; i <= 24; ++i ) {
		const float vc = lo + ( cap - lo ) * static_cast< float >( i ) / 24.f;
		if ( vc <= 0.f )
			continue;
		float v = v0, dist = 0.f;
		int t = 0;
		for ( ; v < vc && t < n; ++t ) {
			v = std::min( v + up, vc );
			dist += v * ipt;
		}
		while ( v > 0.f && t < n ) {
			v = std::max( v - dn, 0.f );
			dist += v * ipt;
			++t;
			if ( dist >= r )
				break;
		}
		if ( v <= 0.f && dist <= r && dist + static_cast< float >( n - t ) * vc * ipt >= r )
			return vc;
		if ( cap <= lo )
			break;
	}
	return -1.f;
}

/* edge surf's guide ( K park / D delta strafe / S stop-in-time ) against the point's wall: the hull parks h off the face, closing 0, before
   it crosses the point z. auto align / tb run after and own the last ulps. ponytail: arrival along the wall gated to the face run, never steered */
void n_movement::impl_t::air_align( c_user_cmd* cmd )
{
	constexpr float k_duck_crop = 0.34f;
	constexpr float k_wish_max  = 450.f;
	constexpr float k_len_slack = 2.f;
	constexpr float k_jump_rise = 66.f; /* 57 jump + 9 air duck lift: a floor further under the seam never rises past it */
	constexpr int k_move_keys   = in_forward | in_back | in_moveleft | in_moveright;
	static int s_cmd    = -1;
	static bool s_own   = false;
	static bool s_fall  = false; /* the owned cmd flew a fall plan */
	static float s_close0 = 0.f; /* your closing when air align took the approach */
	static c_vector s_pick{ };
	g_air_align_owns   = false;
	g_air_align_aa_off = false;
	g_air_align_ledge  = false;
	g_air_align_tb     = false;
	if ( !cmd )
		return;
	if ( s_cmd != cmd->m_command_number - 1 )
		s_own = false;
	s_cmd = cmd->m_command_number;

	c_base_entity* const local = g_ctx.m_local;
	const bool debug           = GET_VARIABLE( g_variables.m_debug_log, bool );
	const auto release         = [ & ]( const char* why ) {
		if ( s_own && debug )
			botox_dbg_log( "AIRAL: release why=%s cmd=%d", why, cmd->m_command_number );
		s_own = false;
	};
	if ( !GET_VARIABLE( g_variables.m_air_align, bool ) || g_ctx.m_eject_restoring || !local || !local->is_alive( ) || !local->get_collideable( ) ||
	     !g_interfaces.m_global_vars_base || !g_input.check_input( &GET_VARIABLE( g_variables.m_air_align_key, key_bind_t ) ) )
		return release( "key" );
	const std::string map = g_interfaces.m_engine_client->get_level_name_short( );
	/* before every yield: edge surf's / tb's own latch must keep finding them armed ( a tb ride's pinned ticks release air align ). tb: hull within
	   64u of the point's face ( tb's own reach picks the wall; armed early = its prediction sync is on before contact ), on its face run, 128u of its seam
	   z = that wall's tb, not any wall in radius. never under another trick's plan ( eb / edge catch / edge skip / air stuck: tb never checks them ) */
	{
		const c_vector& o0  = g_prediction.backup_data.m_origin;
		const c_vector mn   = local->get_collideable( )->get_obb_mins( ), mx = local->get_collideable( )->get_obb_maxs( );
		const bool tb_ok    = !g_air_stuck_holding && !g_edgebug.m_found && !g_edge_catch.active( ) && !g_edge_skip.active( );
		for ( points_check_t& p : m_bounce_points_check ) {
			if ( p.point_type != 3 || !p.active || p.map != map || p.aa_kind == air_align_pj || aal_dist( p, o0 ) > p.radius || !aal_wall( p, local, debug ) )
				continue;
			if ( p.aa_kind == air_align_ps ) {
				if ( p.aa_ledge )
					g_air_align_ledge = true;
				continue;
			}
			if ( !tb_ok || ( p.aa_kind != air_align_tb_head && p.aa_kind != air_align_tb_feet && p.aa_kind != air_align_tb_rise ) )
				continue;
			const float g = es_hull_gap( o0, p.aa_n, p.aa_d, mn, mx );
			if ( g > -0.5f && g <= 64.f && std::fabsf( aal_along( p, p.aa_n, o0.m_x, o0.m_y ) ) <= 2.f * k_len_slack && std::fabsf( o0.m_z - p.pos.m_z - p.aa_dz ) <= 128.f )
				g_air_align_tb = true;
		}
	}
	if ( local->get_move_type( ) != e_move_types::move_type_walk )
		return release( "move" );
	if ( g_air_stuck_holding || edge_surf_latched( cmd ) || g_edgebug.m_found || g_edge_catch.active( ) || g_edge_skip.active( ) || g_wall_climb.active( cmd ) )
		return release( "trick" );

	const int frame = g_interfaces.m_prediction->m_commands_predicted - 1;
	g_prediction.restore_entity_to_predicted_frame( frame );
	const c_vector org = local->get_origin( ), vel = local->get_velocity( );
	const c_vector mins = local->get_collideable( )->get_obb_mins( ), maxs = local->get_collideable( )->get_obb_maxs( );
	/* prediction datamap field, offset 0 on a miss ( route_engine's guard ) */
	const float stam0   = local->get_stamina( ) >= 0.f && local->get_stamina( ) <= 200.f ? local->get_stamina( ) : 0.f;
	const float ipt     = g_interfaces.m_global_vars_base->m_interval_per_tick;
	const float pin     = g_prediction.get_engine_target_predict_z_velocity( );
	static auto sv_airaccelerate = g_interfaces.m_convar->find_var( "sv_airaccelerate" );
	const float fric0            = local->get_surface_friction( );
	const float k_acc            = ( sv_airaccelerate ? sv_airaccelerate->get_float( ) : 12.f ) * ipt * fric0;
	if ( ipt <= 0.f || k_acc <= 0.f )
		return release( "rate" );
	const bool start_gnd = ( g_prediction.backup_data.m_flags & fl_onground ) != 0;
	if ( !start_gnd && std::fabsf( vel.m_z - pin ) < 1e-3f )
		return release( "pinned" );

	/* this cmd's vertical move off one idle sim: a takeoff ( ground + jump ) is an air move ( CheckJumpButton clears the ground before Friction /
	   WalkMove ), an air duck / unduck moves the feet 9 at once, a blocked unduck keeps FL_DUCKING. HandleDuckingSpeedCrop crops on IN_DUCK or
	   FL_DUCKING, a done air unduck does not. the deadline steps from the START that move came from: z1 = z0 + dt ( vz0 + pin ), vz1 = vz0 + 2 pin */
	const bool duck_cmd = ( cmd->m_buttons & in_duck ) != 0;
	c_user_cmd idle     = *cmd;
	idle.m_buttons &= ~k_move_keys;
	idle.m_forward_move = idle.m_side_move = 0.f;
	s_bounds_next       = g_prediction.m_real_max_speed;
	pred_simulate( &idle );
	const bool end_air  = !( local->get_flags( ) & fl_onground ) && local->get_move_type( ) == e_move_types::move_type_walk;
	const bool end_duck = ( local->get_flags( ) & fl_ducking ) != 0;
	const float tall    = local->get_collideable( )->get_obb_maxs( ).m_z;
	const float z_end = local->get_origin( ).m_z, vz_end = local->get_velocity( ).m_z;
	g_prediction.restore_entity_to_predicted_frame( frame );
	/* a fall plan's landing tick: the idle sim lands too. it is an air move ( START airborne ), the plan runs through it off the START itself ( the
	   ground zeroed the END vz ). any other landing / ground START hands off */
	const bool land_tick = !end_air && !start_gnd && s_own && s_fall;
	if ( !end_air && !land_tick )
		return release( start_gnd ? "ground" : "land" );
	const float vz0  = land_tick ? vel.m_z : vz_end - 2.f * pin;
	const float z0   = land_tick ? org.m_z : z_end - ipt * ( vz_end - pin );
	const float crop = duck_cmd || end_duck ? k_duck_crop : 1.f;
	/* a fall plan bets on a hop on the first ground tick, every fall ( user 11-28 "plan every fall": log 18:39 every tb try = rise:hop, a style 0
	   jb / delay hop bind reads live forever ). a wrong bet = a press toward the wall, then you land. bits stay in the no plan log */
	const bool hop_j  = ( m_user_buttons_raw & in_jump ) != 0;
	const bool hop_b  = GET_VARIABLE( g_variables.m_bunny_hop, bool ), hop_a = g_convars.float_or( HASH_BT( "sv_autobunnyhopping" ), 0.f ) != 0.f;
	const bool hop_dh = GET_VARIABLE( g_variables.m_delay_hop, bool ) && g_input.check_input( &GET_VARIABLE( g_variables.m_delay_hop_key, key_bind_t ) );
	const bool hop_jb = GET_VARIABLE( g_variables.m_jump_bug, bool ) && g_input.check_input( &GET_VARIABLE( g_variables.m_jump_bug_key, key_bind_t ) );
	constexpr bool hop = true;

	const float turn      = std::clamp( GET_VARIABLE( g_variables.m_air_align_delta_strafe, float ), 0.f, 15.f );
	const float reach     = std::clamp( GET_VARIABLE( g_variables.m_air_align_reach, float ), 0.f, 64.f );
	const float max_spd   = es_max_speed( local );
	const float authority = k_acc * max_spd * crop;
	const float brake     = std::max( authority, 1.f );
	const float vxy       = vel.length_2d( );

	struct pick_t {
		int i    = -1;
		int kc   = -1;
		char act = 'F';
		c_vector n{ };
		float d = 0.f, gap = 0.f, h = 0.f, v_old = 0.f, v = 0.f, along = 0.f, dist = FLT_MAX;
		bool fall = false;
		float lo = 0.f, at = -1.f, fm = 1.f;
	} best;
	const char* none = "radius", *none_own = "-";
	float none_dist  = FLT_MAX;
	int none_kind    = -1;
	for ( int i = 0; i < static_cast< int >( m_bounce_points_check.size( ) ); ++i ) {
		points_check_t& p = m_bounce_points_check[ i ];
		if ( p.point_type != 3 || !p.active || p.map != map )
			continue;
		const float dist = aal_dist( p, org );
		const bool mine  = s_own && p.pos == s_pick;
		const bool len   = aal_len( p );
		if ( dist > p.radius || ( !mine && dist >= best.dist ) )
			continue;
		const auto miss = [ & ]( const char* why ) {
			if ( mine )
				none_own = why;
			if ( dist < none_dist ) {
				none_dist = dist;
				none      = why;
				none_kind = p.aa_kind;
			}
		};
		if ( !aal_wall( p, local, debug ) ) {
			miss( "wall" );
			continue;
		}
		const float target = p.pos.m_z + p.aa_dz - ( p.aa_kind == air_align_tb_head ? tall : 0.f );
		const bool rise    = p.aa_kind == air_align_tb_rise;
		int kc             = aal_ticks_to( z0, vz0, pin, ipt, target, rise );
		/* tb rise past its rising crossing on a wall seam: feet meet the seam falling ( user 11-28 ), this arc's falling crossing is the deadline.
		   a ledge top has no face over the seam to pin on falling ( lab 11 points: 0 pins at any gap, the pin is the rise off the floor beside it ):
		   the next bhop's plan below ( twin chain: parked 2050 vs 1992, owned wall hits 72 vs 231 ) */
		if ( rise && kc < 0 && !p.aa_ledge )
			kc = aal_ticks_to( z0, vz0, pin, ipt, target, false );
		const c_vector& n  = p.aa_n;
		const float gap    = es_hull_gap( org, n, p.aa_d, mins, maxs );
		/* tb rise on a small ledge: crossed 1-2 ticks after takeoff, no air tick to align in ( log 11-18 mirage 8u step, 10 bhops: rise every
		   arc ). past it = the next bhop's crossing off the floor: the one under you = the one at your landing along the wall ( a step / drop
		   there = no plan ). landing + takeoff are air moves, the plan runs through them */
		/* which fall plan check failed ( log 11-28: every tb miss read just "rise" ) */
		const char* rw = !hop ? "rise:hop" : gap <= 0.f ? "rise:side" : org.m_z <= target - k_jump_rise ? "rise:low" : "rise:floor";
		bool fall = false;
		if ( rise && kc < 0 && hop && gap > 0.f && org.m_z > target - k_jump_rise ) {
			c_trace_filter_tb_world_props filter( local );
			const auto floor_at = [ & ]( const c_vector& at, float& z ) {
				trace_t tr{ };
				ray_t ray( at, c_vector( at.m_x, at.m_y, target - k_jump_rise ), mins, maxs );
				tb_trace( ray, mask_playersolid, &filter, &tr );
				z = tr.m_end.m_z;
				return !tr.m_start_solid && tr.m_fraction < 1.f && tr.m_plane.m_normal.m_z >= 0.7f;
			};
			float f0 = 0.f, f1 = 0.f;
			if ( const int land = floor_at( org, f0 ) ? aal_ticks_to( z0, vz0, pin, ipt, f0 + k_aal_ground_band, false ) : -1; land >= 0 ) {
				const float vn = vel.m_x * n.m_x + vel.m_y * n.m_y, t = static_cast< float >( land + 1 ) * ipt;
				const c_vector at( org.m_x + ( vel.m_x - vn * n.m_x ) * t, org.m_y + ( vel.m_y - vn * n.m_y ) * t, org.m_z );
				rw = "rise:step";
				if ( floor_at( at, f1 ) && std::fabsf( f1 - f0 ) < 0.5f ) {
					kc   = aal_ticks_bhop( z0, vz0, pin, ipt, f0, stam0, duck_cmd || end_duck, start_gnd, target );
					fall = kc >= 0;
					rw   = "rise:jump";
				}
			}
		}
		if ( kc < 0 || gap <= 0.f ) {
			miss( kc < 0 ? rise ? rw : "arc" : "past" );
			continue;
		}
		const float t_arr = static_cast< float >( kc + 1 ) * ipt;
		/* on a ps line: the arrival column must be on it ( the finder walked it at 8u + 3 bisections, its ends are columns that held ) */
		const float along = aal_along( p, n, org.m_x + vel.m_x * t_arr, org.m_y + vel.m_y * t_arr );
		/* an owned plan's straight line arrival ignores its own D turn ( <= 15 deg ): more slack, no mid approach release */
		if ( std::fabsf( along ) > ( mine ? 2.f * k_len_slack : k_len_slack ) ) {
			miss( len ? "len" : "along" );
			continue;
		}
		/* square face: 32 ulps of the wall axis coord ( edge surf's standoff ); pj: inside the lip, a lip is >= k_creep_gap ( 5e-4 ) past the
		   face ( aa_pj_lip ), a hull further off falls past it. tb: 2 ulps, tb yields its park while we own the cmd and its ladder pins from
		   there ( lab 11 points: rise pin dead past 4 - 8 ulps on 5 walls ). slanted face: outside DIST_EPSILON, a hull inside that shell
		   wedges / flips the server's end-pos stuck box ( aa_slanted ). slanted ps pins off act P's press from here ( aal_slant_lab 12-14,
		   mirage + nuke 64 / 128t, f ~1 presses: park 0.05 / 0.03125 / 0.0125 / 0.004 = 360 / 196 / 218 / 184 real pins ) */
		const bool axial  = !aa_slanted( n );
		const bool tb_pt  = p.aa_kind == air_align_tb_head || p.aa_kind == air_align_tb_feet || p.aa_kind == air_align_tb_rise;
		const float u     = es_ulp( std::fabsf( n.m_x ) > 0.5f ? org.m_x : org.m_y );
		float h           = !axial ? 0.05f : p.aa_kind == air_align_pj ? std::max( 2.f * u, 0.5f * n_route::k_creep_gap ) :
		                    tb_pt ? std::max( 2.f * u, 4e-6f ) : std::max( 32.f * u, 5e-4f );
		/* lips your last ticks fall past ( aal_stick ): a ps parks inside a lip narrower than the standoff ( log 11-20: 32 ulps fell past a
		   3.7e-3 .. 3.9e-3 lip 5 / 5, air stuck caught it at 3.6e-3 ), a pj parks outside a lip over its own ( log 11-20: the -156 lip 4u over
		   the -160 pj took 9 landings ). no lip at the target = the old standoff. ponytail: lips > 3 ticks over the crossing unchecked */
		float lo = 0.f, up = -1.f, at = -1.f;
		if ( axial && ( p.aa_kind == air_align_ps || p.aa_kind == air_align_pj ) ) {
			c_trace_filter_tb_world_props filter( local );
			const float s0 = -org.m_x * n.m_y + org.m_y * n.m_x, ds = ( -vel.m_x * n.m_y + vel.m_y * n.m_x ) * ipt;
			float z = z0, vz = vz0;
			for ( int k = 0; k <= kc; ++k ) {
				const float v1 = vz + pin, z1 = z + ipt * v1, sa = s0 + ds * static_cast< float >( k );
				if ( k >= kc - 3 )
					up = std::max( up, aal_stick( n, p.aa_d, sa, sa + ds, std::max( z1, target + 1.f ), z + tall, filter ) );
				if ( k == kc )
					at = aal_stick( n, p.aa_d, sa, sa + ds, target - 1.f, target + 1.f, filter );
				z  = z1;
				vz = v1 + pin;
			}
			if ( at > 2.f * u ) {
				lo = std::max( up, 0.f );
				h  = p.aa_kind == air_align_pj ? lo + h : std::min( h, at - 2.f * u );
				if ( h > at - 2.f * u || h < lo + u ) {
					miss( "lip" );
					continue;
				}
			}
			/* a line end slanted off the walk ( slack ) / a door: no face at the crossing column = no ps there */
			if ( len && at < -0.5f ) {
				miss( "len" );
				continue;
			}
			/* past the dot's old 64u the face run is a line walk only: the crossing column itself must show the lip ( pj ) / a face ( ps ) */
			if ( !len && std::fabsf( s0 + ds * static_cast< float >( kc ) - ( -p.pos.m_x * n.m_y + p.pos.m_y * n.m_x ) ) > 64.f &&
			     ( p.aa_kind == air_align_pj ? at <= 2.f * u : at < -0.5f ) ) {
				miss( "along" );
				continue;
			}
		}
		/* inside the standoff = auto align / tb parked you flush: a K here pulls back out on every tick they leave the cmd alone. under an upper
		   lip it must pull out */
		if ( gap < 0.5f * h && lo <= 0.f )
			return release( "flush" );
		const float v_old = -( vel.m_x * n.m_x + vel.m_y * n.m_y );
		float v           = 0.f;
		/* the guide flies one authority to the deadline: the weakest tick's ( apex window ). twin with air friction: START friction = 150 plane
		   hits ( bhop chain 264 ), weakest = 0 ( 14 ). this tick's own press / turn / H keep the real START authority */
		const float fm    = aal_fric_min( fric0, vz0, pin, kc );
		const float plan  = authority * fm / fric0;
		char act          = edge_surf_guide( gap - h, gap, lo - h, v_old, vxy, kc, plan, turn, reach, mine, ipt, v );
		/* far walls: D's turn in past edge surf's d2 cap leaves velocity near the normal, the turn back has no authority and S presses the rest
		   off your speed ( twin: 250 -> 23 u/s ). capped there <= ~8 u/s lost; undershoot ( that cap can't get there by the crossing ) lifts it
		   to the triangle peak that does, at most half your speed ( twin: aligned 54.6 -> 63.4 %, worst 15 u/s more in 3 / 2880 ) */
		const float cap = std::max( std::min( 60.f, 0.24f * vxy ),
		                            std::min( 2.f * ( gap - h ) / ( static_cast< float >( std::max( kc - 3, 1 ) ) * ipt ), 0.5f * vxy ) );
		/* a run-in already over the cap: the turn in it wanted is no tick at all, the guide flies it again straight ( S brakes in time ). log 11-18
		   sill: D clamped to 0 every 2nd tick at closing 148 = no brake till H, too late = wall hit */
		if ( act == 'D' && v > 0.f && v_old + v > cap ) {
			if ( v_old < cap )
				v = cap - v_old;
			else
				act = edge_surf_guide( gap - h, gap, lo - h, v_old, vxy, kc, plan, 0.f, reach, mine, ipt, v );
		}
		/* far / late: no plan under the guide's own turn cap. the slowest closing that still parks 1/32 s before the crossing ( turn in d a tick,
		   brake 0.9 plan a tick = the brake guard's ) = U to that, held ( v 0 ) once there; the guide / brake guard stop it. the undershoot U
		   below only reaches the face at the crossing, never parked ( twin: single arc 1885 -> 1957 of 3200 aligned, bhop chain 1931 -> 2050 of
		   2304 parked, mean speed lost 9.26 -> 9.31 ) */
		if ( act == 'F' && turn > 0.f && vxy > 30.f ) {
			const float d  = std::min( 30.f, authority ) * std::sqrt( std::max( vxy * vxy - v_old * v_old, 0.f ) ) / vxy;
			const int lead = std::max( 1, static_cast< int >( 0.03125f / ipt + 0.5f ) );
			if ( const float v_c = d >= 1.f ? aal_park_cruise( gap - h, v_old, kc - lead, d, 0.9f * plan, 0.5f * vxy, ipt ) : -1.f; v_c >= 0.f ) {
				act = 'U';
				v   = std::clamp( v_c - v_old, 0.f, d );
			}
		}
		/* edge surf's let_go: an approach we own never goes back closing faster than reaches the face by the crossing, nor while your keys
		   could reach the face from here ( one tick of full air accel + its brake ) */
		const float v_ok = std::max( 0.f, ( gap - h ) / ( static_cast< float >( kc + 1 ) * ipt ) );
		const float v_1  = std::max( v_old, 0.f ) + std::max( 30.f, std::min( k_acc * max_spd, 30.f + vxy ) );
		if ( act == 'F' && mine && ( v_old > v_ok || gap <= v_1 * ipt * ( 2.f + v_1 / ( 2.f * brake ) ) + 0.05f ) ) {
			act = 'H';
			v   = std::min( v_old, v_ok );
		}
		/* undershoot: no park fits before the crossing but the capped closing still gets there one tick after it = turn in anyway ( U ), the
		   guide / H take it once a plan or the face comes in reach. U turns at full air accel ( 30 u/s ), your delta strafe angle only sizes D
		   ( user 11-21 "fire if you undershoot": twin +11 aligned, 0 hits, same speed lost ) */
		if ( const float v_u = ( gap - h ) / ( static_cast< float >( kc + 2 ) * ipt ); act == 'F' && turn > 0.f && vxy > 30.f && v_u <= cap && v_old < v_u ) {
			const float d = std::min( 30.f, authority ) * std::sqrt( std::max( vxy * vxy - v_old * v_old, 0.f ) ) / vxy;
			if ( d >= 1.f ) {
				act = 'U';
				v   = std::min( d, v_u - v_old );
			}
		}
		if ( act == 'F' ) {
			miss( "plan" );
			continue;
		}
		best = { i, kc, act, n, p.aa_d, gap, h, v_old, v, along, mine ? -1.f : dist, fall, lo, at, fm };
	}
	if ( best.i < 0 ) {
		static unsigned long long s_none_next = 0ull;
		if ( const unsigned long long now = GetTickCount64( ); debug && none_dist < FLT_MAX && now >= s_none_next ) {
			s_none_next = now + 1000ull;
			/* hop bits: jump held raw / bunny hop / sv_autobunnyhopping / delay hop key / jb key ( log 11-28: every tb miss rise:hop ) */
			botox_dbg_log( "AIRAL: no plan why=%s kind=%d own=%s dist=%.1f xy=%.1f vz=%.1f hop=j%db%da%ddh%djb%d", none, none_kind, none_own, none_dist, vxy, vel.m_z,
			               hop_j ? 1 : 0, hop_b ? 1 : 0, hop_a ? 1 : 0, hop_dh ? 1 : 0, hop_jb ? 1 : 0 );
		}
		/* let go: the owned plan is gone ( gate / arc / past ) but its own closing still runs at the face. log 13:21 mirage -456 ledge: S at gap 9.3
		   closing 46, plan lost, feet 46u over the top = flew over it onto the ledge 5x. turn out only what air align added ( you keep your run-in ),
		   one tick of delta strafe a tick, speed kept ( twin chain: owned hits 72 -> 24, plan hits 12 -> 0, mean speed +0.3 ) */
		if ( s_own && turn > 0.f && vxy > 30.f )
			for ( int i = 0; i < static_cast< int >( m_bounce_points_check.size( ) ) && best.i < 0; ++i ) {
				const points_check_t& p = m_bounce_points_check[ i ];
				if ( p.point_type != 3 || p.pos != s_pick || p.aa_state != 1 )
					continue;
				const float gap = es_hull_gap( org, p.aa_n, p.aa_d, mins, maxs ), v_old = -( vel.m_x * p.aa_n.m_x + vel.m_y * p.aa_n.m_y );
				const float into = std::sqrt( std::max( vxy * vxy - v_old * v_old, 0.f ) ) / vxy;
				const float dv   = std::min( v_old - std::max( s_close0, 0.f ), std::min( 30.f, authority ) * into );
				if ( gap > 0.f && gap < 0.5f * v_old && dv >= 1.f )
					best = { i, -1, 'G', p.aa_n, p.aa_d, gap, 0.f, v_old, -dv, 0.f, -1.f, false, 0.f, -1.f, 1.f };
			}
		if ( best.i < 0 )
			return release( s_own && none_own[ 0 ] != '-' ? none_own : "none" );
	}

	const c_vector n    = best.n;
	const float yaw_in  = rad2deg( std::atan2f( -n.m_y, -n.m_x ) );
	c_user_cmd base     = *cmd;
	base.m_buttons &= ~k_move_keys;
	/* AirAccelerate inverse on the wall normal ( edge surf press_v ): closing v_old -> v_t, VectorNormalize's FLT_EPSILON kept */
	const auto press = [ & ]( const float v_t ) {
		float w = v_t >= best.v_old ? std::max( ( v_t - best.v_old ) / k_acc, v_t ) : -std::max( ( best.v_old - v_t ) / k_acc, -v_t );
		w += w >= 0.f ? FLT_EPSILON : -FLT_EPSILON;
		w                = std::clamp( w / crop, -k_wish_max, k_wish_max );
		c_user_cmd c     = base;
		c.m_forward_move = std::fabsf( w );
		c.m_side_move    = 0.f;
		move_fix_to_yaw( w >= 0.f ? yaw_in : yaw_in + 180.f, c );
		return c;
	};
	/* delta strafe: wish square to the velocity moves the closing speed by dv, speed kept */
	const auto turn_cmd = [ & ]( const float dv ) {
		float px = -vel.m_y / vxy, py = vel.m_x / vxy, into = -( px * n.m_x + py * n.m_y );
		if ( ( into < 0.f ) != ( dv < 0.f ) ) {
			px   = -px;
			py   = -py;
			into = -into;
		}
		const float add  = std::min( std::fabsf( dv ) / std::max( std::fabsf( into ), 1e-3f ), 30.f );
		c_user_cmd c     = base;
		c.m_forward_move = std::min( std::max( add / k_acc, add ) / crop, k_wish_max );
		c.m_side_move    = 0.f;
		move_fix_to_yaw( rad2deg( std::atan2f( py, px ) ), c );
		return c;
	};
	/* user 11-28 "make air align use delta strafe": every closing change ( K / S / H / the v brake ) turns your velocity when one tick of air
	   accel square to it reaches it ( same closing, speed kept: a straight press brakes a run at the wall ). out of reach ( running straight at
	   the wall, into ~ 0 ) = the press */
	const auto steer = [ & ]( const float v_t ) {
		const float dv = v_t - best.v_old;
		if ( turn > 0.f && vxy > 30.f && dv != 0.f ) {
			const float into = std::sqrt( std::max( vxy * vxy - best.v_old * best.v_old, 0.f ) ) / vxy;
			if ( std::fabsf( dv ) <= std::min( 30.f, authority ) * into )
				return turn_cmd( dv );
		}
		return press( v_t );
	};
	c_user_cmd out = best.act == 'D' || best.act == 'U' || best.act == 'G' ? turn_cmd( best.v ) : steer( best.v );
	/* brake guard: the closing this tick leaves must still stop by the standoff under a full straight brake ( 0.9 authority a tick ), else brake
	   now ( log 22:09: D / S ran closing to 60..88 u/s at 2..14u, the turn brake it banked on came late, past the face 26x ). G: turn only */
	if ( best.act != 'G' ) {
		const float c1 = best.act == 'D' || best.act == 'U' ? best.v_old + best.v : best.v;
		const float r = std::max( best.gap - best.h, 0.f ), a = 0.9f * authority;
		const float kk = std::floor( ( std::sqrt( 1.f + 8.f * r / ( a * ipt ) ) - 1.f ) * 0.5f );
		const float v_stop = r / ( ( kk + 1.f ) * ipt ) + kk * a * 0.5f;
		if ( c1 > 0.f && c1 > v_stop + 1e-3f ) {
			best.v   = std::max( v_stop, best.v_old - authority );
			best.act = 'B';
			out      = press( best.v );
		}
	}

	/* slanted ps ( aal_slant_lab 12-14, 572 real diagonal seams mirage / nuke, 64 + 128t ): the crossing tick pins off a press sized to the gap
	   ( dx = f x gap, windows at f 1 .. 1.2 and 2 .. 4 ). no press / AA's 9 wish: 2 pins, these 11: 601 ( oracle 614 ). flown, first pin
	   ( airborne, vz = pin, xy >= 1: lumia's; xy 0 = an allsolid wedge, TryPlayerMove zeroed the velocity ) is sent */
	const points_check_t& pt = m_bounce_points_check[ best.i ];
	const bool slant_ps      = pt.aa_kind == air_align_ps && aa_slanted( n );
	bool pin_p               = false;
	if ( slant_ps && best.kc >= 0 && best.kc <= 1 && best.gap > 0.f )
		for ( const float f : { 1.f, 0.97f, 1.03f, 1.07f, 1.12f, 1.2f, 1.6f, 2.f, 2.5f, 3.f, 3.5f } ) {
			c_user_cmd c  = press( f * best.gap / ipt );
			s_bounds_next = g_prediction.m_real_max_speed;
			pred_simulate( &c );
			pin_p = !( local->get_flags( ) & fl_onground ) && local->get_move_type( ) == e_move_types::move_type_walk &&
			        std::fabsf( local->get_velocity( ).m_z - pin ) < 1e-3f && local->get_velocity( ).length_2d( ) >= 1.f;
			g_prediction.restore_entity_to_predicted_frame( frame );
			if ( pin_p ) {
				best.act = 'P';
				best.v   = f * best.gap / ipt;
				out      = press( best.v );
				break;
			}
		}

	/* flown first: lands = hands off, closing past half the standoff = brake on the normal ( why=v ) */
	char why = pin_p ? 'p' : '-';
	if ( !pin_p ) {
		s_bounds_next = g_prediction.m_real_max_speed;
		c_user_cmd probe = out;
		pred_simulate( &probe );
		const bool gnd           = ( local->get_flags( ) & fl_onground ) != 0 || local->get_move_type( ) != e_move_types::move_type_walk;
		const float ge           = es_hull_gap( local->get_origin( ), n, best.d, mins, maxs );
		/* a pj point's landing on its lip top IS the pj: that cmd is sent as planned. a tb rise's fall plan lands as planned on the floor: its
		   press holds the closing into the takeoff ( twin: you pressing on that tick instead = 2146 / 2304 rows hit the face ) */
		/* lip = grounded 0..2u over the dot: CategorizePosition's 2u probe grounds without moving the feet ( log 11-29 mirage pj -177.97: END -175.9
		   read "land", released, tb's park ducked that cmd ( feet +9 ) = no landing, then a head seam bounce, 4 / 6 runs ) */
		const float lz  = local->get_origin( ).m_z - pt.pos.m_z;
		const bool lip  = gnd && pt.aa_kind == air_align_pj && lz > -0.05f && lz < 2.f;
		const bool keep = gnd && best.fall && ge > 0.f && local->get_move_type( ) == e_move_types::move_type_walk;
		g_prediction.restore_entity_to_predicted_frame( frame );
		if ( gnd && !lip && !keep )
			return release( "land" );
		if ( lip )
			why = 'j';
		else if ( ge < best.gap && ge < best.lo + 0.5f * ( best.h - best.lo ) ) {
			out = steer( 0.f );
			why = 'v';
		} else if ( keep )
			why = 'l';
	}

	cmd->m_forward_move = out.m_forward_move;
	cmd->m_side_move    = out.m_side_move;
	cmd->m_buttons      = out.m_buttons;
	g_air_align_owns    = true;
	/* a fall plan's park holds ~40 ticks to the takeoff, tb takes the last ulps there: auto align's contact seek would only shove it in. slanted
	   ps: act P pins it, AA's seek shoves the gap the press is sized off */
	g_air_align_aa_off  = pt.aa_kind == air_align_pj || best.fall || slant_ps || best.gap > 2.f * best.h || std::fabsf( best.v_old ) > 1.f;
	if ( !s_own )
		s_close0 = best.v_old;
	s_own               = true;
	s_fall              = best.fall;
	s_pick              = pt.pos;
	s_aal_sent.cmd      = cmd->m_command_number;
	s_aal_sent.duck     = duck_cmd;
	s_aal_sent.crop     = crop;
	aal_wish( *cmd, s_aal_sent.wx, s_aal_sent.wy );

	static unsigned long long s_next = 0ull;
	static char s_last              = 0;
	if ( const unsigned long long now = GetTickCount64( ); debug && ( now >= s_next || best.act != s_last ) ) {
		s_next = now + 250ull;
		s_last = best.act;
		botox_dbg_log( "AIRAL: act=%c why=%c kind=%d gap=%.4e h=%.1e close=%.3f v=%.3f kc=%d fall=%d stam=%.1f along=%.1f xy=%.1f vz=%.1f duck=%d crop=%.2f fm=%.2f dz=%.1f gnd=%d n=%.3f %.3f pos=%.1f %.1f %.1f lo=%.3e at=%.3e len=%d tb=%d",
		               best.act, why, pt.aa_kind, best.gap, best.h, best.v_old, best.v, best.kc, best.fall ? 1 : 0, stam0, best.along, vxy, vel.m_z,
		               duck_cmd ? 1 : 0, crop, best.fm, z0 - org.m_z, start_gnd ? 1 : 0, n.m_x, n.m_y, org.m_x, org.m_y, org.m_z, best.lo, best.at,
		               aal_len( pt ) ? 1 : 0, g_air_align_tb ? 1 : 0 );
	}
}

/* end of create move: a later feature that only flipped the duck bit ( auto crouch, pixel surf, tb auto duck, eb ) changed this cmd's crop,
   the press is rescaled to the wish it was sized for. a rewritten move = no longer ours ( indicator ) */
void air_align_final_stamp( c_user_cmd* cmd )
{
	if ( !cmd || s_aal_sent.cmd != cmd->m_command_number ) {
		g_air_align_owns = g_air_align_aa_off = false;
		return;
	}
	float wx = 0.f, wy = 0.f;
	aal_wish( *cmd, wx, wy );
	if ( std::fabsf( wx - s_aal_sent.wx ) + std::fabsf( wy - s_aal_sent.wy ) > 1e-3f ) {
		g_air_align_owns = g_air_align_aa_off = false;
		return;
	}
	const bool duck = ( cmd->m_buttons & in_duck ) != 0;
	if ( duck == s_aal_sent.duck )
		return;
	float s       = s_aal_sent.crop / ( duck ? 0.34f : 1.f );
	const float m = std::max( std::fabsf( cmd->m_forward_move ), std::fabsf( cmd->m_side_move ) ) * s;
	if ( m > 450.f )
		s *= 450.f / m;
	cmd->m_forward_move *= s;
	cmd->m_side_move *= s;
	if ( GET_VARIABLE( g_variables.m_debug_log, bool ) )
		botox_dbg_log( "AIRAL: stamp duck %d -> %d scale=%.3f cmd=%d", s_aal_sent.duck ? 1 : 0, duck ? 1 : 0, s, cmd->m_command_number );
}
