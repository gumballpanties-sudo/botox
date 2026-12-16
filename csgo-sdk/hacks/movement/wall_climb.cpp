#include "wall_climb.h"
#include "movement_internal.h"
#include "texturebug.h"
#include "texturebug_common.h"
#include "edgebug.h"
#include <cfloat>
#include <format>
#include <vector>

extern bool HITGODA;
/* edge_surf.cpp: an edge surf feet approach owned the last cmd ( its fall back over a ledge top is not a climb ) */
bool edge_surf_latched( const c_user_cmd* cmd );
bool botox_is_ladder_trace( const trace_t& tr ); /* movement.cpp */
extern bool HITGODA2;
extern bool HITGODA3;
extern bool g_les_surf_owns;

// wc2 ( tools/wc_engine/fl_lab.cpp P57 ): a disp lip lands only from the first 1-2 float positions off the face, so the hull is
// parked flush every air tick ( tb style press ladder ) and caught by the same ladder, or by a pin just over the lip.
// 10-31 back from the 10-10 ebanat port: lab 5016 hops 64t, first catches ebanat 21, keys alone 186, this 2915, beam oracle 3633
// 11-02 = lab P71 ( P68 + seam + pin catch other stance ), FL_NOISE 1: first 2304 -> 2359, rows 3006 -> 3066, seam snags wallA 128 -> 27
// 11-05 = lab P88 / P89 ( unfreeze, disp face first at a corner, pin exit memory, no park off latch ): vs the game before ( P82 + latch )
// online first 2724 -> 2874, stuck runs 179 -> 0, longest pin 137 -> 2 ticks; noise first 2151 -> 2489, wiggle 1844 -> 1604
namespace
{
	constexpr float k_contact      = 0.05f;
	constexpr float k_pin_reach    = 1.f;
	constexpr float k_wall_nz      = 0.35f;
	constexpr float k_hull_step    = 0.03125f;
	constexpr float k_fine_lo      = 5e-4f; /* ladder rungs in F = the wish that moves the hull 1/32u in one tick */
	constexpr float k_fine_hi      = 0.05f;
	constexpr float k_fine_ratio   = 1.3f;
	constexpr float k_away_lo      = 3e-3f; /* away rungs from here: smaller ones move the hull under 1 float */
	constexpr float k_coarse[ ]    = { 0.1f, 0.2f, 0.4f, 0.84f, 1.2f, 2.f };
	constexpr float k_along_fwd[ ] = { 5.f, 30.f, 0.875f, 15.f };
	constexpr float k_along_off[ ] = { 85.999f, 86.999f, 87.999f }; /* 111 antoha offsets, side opposite velocity's tangent */
	constexpr float k_rise_vz      = 150.f; /* CategorizePosition never grounds zvel > 140 */
	constexpr int k_hold_ticks     = 8;
	constexpr int k_pin_tries      = 3;
	constexpr int k_exit_look      = 3;
	constexpr float k_keys_ulp     = 1.3e-4f;
	constexpr float k_glue_xy      = 1.f; /* a park ending under this xy is dead on the face: your keys win the speed check even off the wall */
	constexpr float k_park_keep    = 2.f; /* park ends this much slower in xy than your keys = your keys ( lab P42: park cost -91%, catches -2.6% ) */
	constexpr float k_land_above   = 2.f;
	constexpr float k_low_ledge    = 10.f; /* a land this far under your jump floor = a ledge you fall past, not a climb */
	constexpr int k_reserve_sims   = 24;
	constexpr int k_commit_sims    = 3;
	constexpr float k_time_share   = 0.6f;
	constexpr float k_slow_xy      = 200.f;
	constexpr float k_slow_ratio   = 0.5f;
	constexpr float k_pin_sign_xy  = 5.f;
	constexpr float k_jump_share   = 0.8f; /* wc_air_jump_step: jump must reach 80% of ideal vz */
	constexpr int k_back_steps     = 16;
	constexpr float k_seam_off     = 0.03125f;
	constexpr float k_seam_below   = 64.f;
	constexpr float k_seam_floor   = 2.f;
	constexpr float k_leave_cos    = 0.5f;
	constexpr int k_robust_parks   = 3; /* lab P62 */
	constexpr float k_robust_vel   = 0.002f;
	/* 11-12 18:35 log, mirage brush wall n ( 0.028, -1 ): the server START sits up to 3 x 2^-11 ( 0.0015u ) off the client's on the face axis
	   ( WC DIV 30 / 50 ticks ). a flush park ( gap 0.0003 ) that then slides into the tilted face = server allsolid, xy 220 -> 0 ( 5 / 15 hops;
	   lab `tick` replays the pin from the logged START shifted 2 steps ). brush walls: parks + your keys must END this far off the face, away
	   rungs park too ( de-flush ). disp walls keep flush ( lips land from the first floats off the face; lab P94 disp -3% catches, +57% speed lost ).
	   lab brushY P90 -> P94: pinned ticks 3250 -> 209 ( face drift 4% ), 1107 -> 0 ( online ), speed lost 22095 -> 10853 u/s. COST: a brush seam
	   under 0.002 wide ( 11-12 lip -175.43, gap 3e-5 ) needs flush: slider m_wall_climb_park_margin, 0 = old flush */
	constexpr float k_park_margin_max = 0.004f;
	constexpr float k_snag_along   = 2.f;   /* lab P69: along wall speed a seam snag is judged on */
	constexpr float k_snag_keep    = 0.25f; /* a sim that ends under this share of it snagged */
	constexpr float k_spot_step    = 2.f;
	constexpr float k_spot_rise    = 10.f;
	constexpr int k_spot_ticks     = 64;
	constexpr int k_spot_tick_sims = 36; /* one replay tick worst case: 16 ladder + 2 pin holds x 8 + 1 */
	constexpr int k_spot_pin_hold  = 8;
	constexpr float k_spot_snap    = 0.25f;
	constexpr float k_spot_look    = 4.f; /* ticks of along speed counted when walking to the spot */
	constexpr float k_spot_along[ ] = { 0.f, 10.f, -10.f, 25.f, -25.f, 60.f, -60.f, 150.f, -150.f, 250.f, -250.f };
	constexpr int k_spot_slot_base = 62, k_spot_slot_roll = 63;
	constexpr int k_viz_ticks = 16;
	constexpr float k_steer_targets[ ] = { -30.f, -12.f, 0.f, 12.f, 30.f }; /* along wall u/s, lab P76 */
	constexpr int k_steer_delay      = 5;   /* job slices ( + the jump tick ), steer from this tick after the job START. lab P91: 4 -> 5 = 3055 -> 3135 first */
	constexpr int k_steer_tick_sims  = 150;
	constexpr int k_steer_max        = 6;   /* steer ticks to reach the target */
	constexpr int k_steer_roll_ticks = 80;
	constexpr float k_steer_done     = 0.5f;
	constexpr float k_steer_ratio    = 8.f; /* replay ladder 0 + 5e-4 x8 .. 0.032 F ( x4 caught the same for 10% more sims ) */
	constexpr float k_steer_wish     = 250.f;
	constexpr float k_steer_pre_org  = 0.01f; /* jump tick job: air tick 1 START off its prediction by more = fresh job ( online drift ~6e-4u ) */
	constexpr float k_steer_pre_vel  = 0.1f;
	constexpr int k_follow_rungs     = 4;   /* follow ladder 0, 5e-4, 4e-3, 0.032 F ( the replay's, k_steer_ratio 8 ) */
	/* flush rung ( lab P96 / P97, 11-29 13:21 log mirage brush wall n ( 0.028, -1 ) = 3 stacked brushes on ONE plane ): the seam top grounds
	   only from the last float before the face ( 12 / 12 lands exact gap < 6e-5, 0 / 13 misses at 9e-5+ ). the x1.3 ladder got there in ~9
	   ticks from the 1/32 rest ( a press, then a tick the face clips its speed, 23% of the gap left a round ) and a margin park never did.
	   one away sim reads the speed a wish unit adds ( duck crop, friction ), then one press ends on that float, sent only when it lands.
	   ends = half floats off the face ( the float grid's phase moves with x ). lab brushY sub grid first catch: margin 0.002 0 -> 54
	   ( steer on 7 -> 53 ), margin 0 65 -> 67 ( 57 -> 62; online 62 -> 65, face drift 27 -> 38 ), pins same. brush walls only ( disp
	   walls 232 -> 234 first, 323 -> 318 rows ) */
	constexpr float k_flush_ends[ ]  = { 1.f, 2.f, 0.f };
	constexpr float k_flush_calib    = 1.f;  /* away wish of the read sim, 4x your speed off the face when that is more */
	constexpr float k_flush_wish     = 30.f; /* sv_air_max_wishspeed: past it the accel is not one line */
	/* flush dither ( lab FL_FRDITH, 12-02 ): the face is tilted, so the gap float grid's phase rides nx * x and the landing float's trace
	   rounds per x float too. lab brushY falls: 52% of the lip window presses were clipped at the face, 18% ended in the window with no
	   ground. the half float press again with a hair of along wish ( 1, 2 .. wish units against your along speed, at rest +-1, +-2 =
	   END x a few floats over, ~0.2 u/s a unit ), sent only when it lands. brushY sub grid first / rows 54 / 77 -> 69 / 103, online
	   31 / 43 -> 47 / 71, speed lost same, +5 sims a tick ( worst +8 ). 8 tries = the same catches. known waste: a START still closing on
	   the face ( flush_wish's addspeed branch ) and along speed 1..2 u/s = some dead tries */
	constexpr int k_flush_dither     = 4;
	constexpr float k_flush_dstep    = 1.f;
	constexpr float k_jump_vz        = 100.f; /* a hop that ever rose this fast left the ground with a jump ( logged jumps 216+, a walk off <= 0 ) */
	/* unfreeze ( lab P88 ): the end must clear the face by DIST_EPSILON 1/32 ( wish 5 = 0.015u stays allsolid ), 30 = 0.088u, full = 0.47u */
	constexpr float k_free_wish[ ]   = { 30.f, 450.f };
	constexpr float k_free_off[ ]    = { 0.f, 45.f, -45.f, 90.f, -90.f, 135.f, -135.f, 180.f };

	enum e_wc_count {
		wc_land, wc_flip, wc_pin_catch, wc_hold, wc_park, wc_keys, wc_along, wc_own, wc_leave, wc_aa_leave, wc_exit, wc_exit_none, wc_far, wc_rise,
		wc_scan_cut, wc_cut, wc_div, wc_div_stomp, wc_stomp, wc_yield, wc_ramp, wc_skip, wc_jump_back, wc_jump_strip, wc_as_take, wc_pin_miss,
		wc_park_keep, wc_away, wc_robust, wc_spot, wc_spot_sims, wc_hold_land, wc_low, wc_leave_hang, wc_seam, wc_seam_park, wc_pin_flip, wc_st_job, wc_st_pick,
		wc_st_tick, wc_st_sims, wc_st_pre, wc_st_pre_drop, wc_wig, wc_hold_along, wc_frozen, wc_free, wc_exit_mem, wc_unglue, wc_cmiss_land, wc_cmiss_flip, wc_cmiss_pinc, wc_commit, wc_follow, wc_follow_land, wc_follow_off, wc_margin, wc_flush, wc_dither, wc_fall_land, wc_ticks, wc_sims, wc_max
	};
	int s_count[ wc_max ]{ };
	long long s_us = 0ll, s_us_worst = 0ll;
	unsigned long long s_log_next = 0ull;

	struct sim_out_t {
		c_vector m_origin{ }, m_vel{ };
		int m_flags = 0;
	};

	using n_tb::move_fix_to_yaw;

	const std::vector< float >& fine_rungs( )
	{
		static const std::vector< float > v = [ ] {
			std::vector< float > r{ 0.f };
			for ( float m = k_fine_lo; m <= k_fine_hi; m *= k_fine_ratio )
				r.push_back( m );
			return r;
		}( );
		return v;
	}

	bool wish_leaves_wall( const c_user_cmd& c, const c_vector& n )
	{
		const float p = deg2rad( c.m_view_point.m_x ), y = deg2rad( c.m_view_point.m_y ), r = deg2rad( c.m_view_point.m_z );
		const float sp = std::sinf( p ), cp = std::cosf( p ), sy = std::sinf( y ), cy = std::cosf( y ), sr = std::sinf( r ), cr = std::cosf( r );
		float fx = cp * cy, fy = cp * sy, rx = -sr * sp * cy + cr * sy, ry = -sr * sp * sy - cr * cy;
		if ( const float l = std::sqrtf( fx * fx + fy * fy ); l > 0.f )
			fx /= l, fy /= l;
		if ( const float l = std::sqrtf( rx * rx + ry * ry ); l > 0.f )
			rx /= l, ry /= l;
		const float wx = fx * c.m_forward_move + rx * c.m_side_move;
		const float wy = fy * c.m_forward_move + ry * c.m_side_move;
		const float l  = std::sqrtf( wx * wx + wy * wy );
		return l > 0.f && ( wx * n.m_x + wy * n.m_y ) > k_leave_cos * l;
	}

	float face_d( const c_vector& o, const c_vector& n ) { return o.m_x * n.m_x + o.m_y * n.m_y + o.m_z * n.m_z; }

	/* hull gap to the face plane ( trace plane dist = the raw brush plane, CM_ClipBoxToBrush offsets the hull itself ): nearest hull corner,
	   16 x 16, top at the hull height when the plane leans over. 0 = the engine's allsolid edge. lab fl_lab face_gap */
	float face_gap( const c_vector& o, const c_vector& n, const float dist, const bool duck )
	{
		return face_d( o, n ) - dist - 16.f * ( std::fabsf( n.m_x ) + std::fabsf( n.m_y ) ) + ( n.m_z < 0.f ? n.m_z * ( duck ? 54.f : 72.f ) : 0.f );
	}

	// face_gap in double: the last float before the face is 6e-5 wide at 540u, float math rounds it away
	double face_gap_d( const c_vector& o, const c_vector& n, const float dist, const bool duck )
	{
		return static_cast< double >( o.m_x ) * n.m_x + static_cast< double >( o.m_y ) * n.m_y + static_cast< double >( o.m_z ) * n.m_z - dist -
		       16.0 * ( std::fabs( static_cast< double >( n.m_x ) ) + std::fabs( static_cast< double >( n.m_y ) ) ) + ( n.m_z < 0.f ? n.m_z * ( duck ? 54.0 : 72.0 ) : 0.0 );
	}

	void world_wish( const float yaw, const float f, const float s, float& x, float& y )
	{
		const float a = deg2rad( yaw );
		x = f * std::cosf( a ) + s * std::sinf( a );
		y = f * std::sinf( a ) - s * std::cosf( a );
	}
}

bool n_wall_climb::impl_t::caught( const c_user_cmd* cmd ) const
{
	return cmd && m_catch_cmd == cmd->m_command_number;
}

bool n_wall_climb::impl_t::active( const c_user_cmd* cmd ) const
{
	return cmd && m_active_cmd == cmd->m_command_number;
}

// world wish, not raw fwd / side: silent view rotates the cmd every tick and keeps the wish
bool n_wall_climb::impl_t::wish_moved( const c_user_cmd* cmd ) const
{
	constexpr int k_move_buttons = in_jump | in_duck;
	float sx, sy, nx, ny;
	world_wish( m_sent_yaw, m_sent_fwd, m_sent_side, sx, sy );
	world_wish( cmd->m_view_point.m_y, cmd->m_forward_move, cmd->m_side_move, nx, ny );
	return std::fabsf( nx - sx ) + std::fabsf( ny - sy ) > 1e-3f || ( cmd->m_buttons & k_move_buttons ) != ( m_sent_buttons & k_move_buttons );
}

void n_wall_climb::impl_t::check_stomp( const c_user_cmd* cmd )
{
	if ( !cmd )
		return;
	constexpr int k_move_buttons = in_jump | in_duck;
	const bool stomped = cmd->m_forward_move != m_sent_fwd || cmd->m_side_move != m_sent_side ||
	                     ( cmd->m_buttons & k_move_buttons ) != ( m_sent_buttons & k_move_buttons );
	// 11-05 log: raw compare marked 41 / 45 ticks stomped ( silent view rotation ) and hid their WC DIV lines
	if ( m_pred_cmd == cmd->m_command_number )
		m_pred_stomped = wish_moved( cmd );
	if ( caught( cmd ) && stomped )
		botox_dbg_log( "WC STOMP: fwd %.4f->%.4f side %.4f->%.4f j/d %d%d->%d%d", m_sent_fwd, cmd->m_forward_move, m_sent_side, cmd->m_side_move,
		               ( m_sent_buttons & in_jump ) != 0, ( m_sent_buttons & in_duck ) != 0, ( cmd->m_buttons & in_jump ) != 0,
		               ( cmd->m_buttons & in_duck ) != 0 );
	trace_stomp( cmd, "end" );
}

void n_wall_climb::impl_t::trace_stomp( const c_user_cmd* cmd, const char* stage )
{
	if ( !cmd || m_stomp_cmd == cmd->m_command_number || ( !active( cmd ) && !caught( cmd ) ) || !wish_moved( cmd ) )
		return;
	float sx, sy, nx, ny;
	world_wish( m_sent_yaw, m_sent_fwd, m_sent_side, sx, sy );
	world_wish( cmd->m_view_point.m_y, cmd->m_forward_move, cmd->m_side_move, nx, ny );
	m_stomp_cmd = cmd->m_command_number;
	++s_count[ wc_stomp ];
	botox_dbg_log( "WC STOMP@%s: wish %.3f,%.3f->%.3f,%.3f fwd %.3f->%.3f side %.3f->%.3f yaw %.2f->%.2f j/d %d%d->%d%d catch=%d", stage, sx, sy, nx, ny,
	               m_sent_fwd, cmd->m_forward_move, m_sent_side, cmd->m_side_move, m_sent_yaw, cmd->m_view_point.m_y, ( m_sent_buttons & in_jump ) != 0,
	               ( m_sent_buttons & in_duck ) != 0, ( cmd->m_buttons & in_jump ) != 0, ( cmd->m_buttons & in_duck ) != 0, caught( cmd ) ? 1 : 0 );
}

// ebanat 0x1054b3: on press, slope of the surface you look at
void n_wall_climb::impl_t::show_wall_slope( )
{
	const bool down = GET_VARIABLE( g_variables.m_show_wall_slope, bool ) &&
	                  g_input.check_input_live( &GET_VARIABLE( g_variables.m_show_wall_slope_key, key_bind_t ) );
	const bool press = down && !m_slope_down;
	m_slope_down     = down;
	c_base_entity* const local = g_ctx.m_local;
	if ( !press || !local || !local->is_alive( ) )
		return;
	c_angle view{ };
	g_interfaces.m_engine_client->get_view_angles( view );
	const float p = deg2rad( view.m_x ), y = deg2rad( view.m_y );
	const c_vector eye = local->get_eye_position( );
	const c_vector dir( std::cosf( p ) * std::cosf( y ), std::cosf( p ) * std::sinf( y ), -std::sinf( p ) );
	c_trace_filter filter( local );
	trace_t tr{ };
	ray_t ray( eye, eye + dir * 500.f );
	g_interfaces.m_engine_trace->trace_ray( ray, mask_playersolid, &filter, &tr );
	if ( tr.m_fraction >= 1.f || tr.m_start_solid )
		return;
	movement_add_window( 5, std::format( "wall slope: {:.7f}", rad2deg( std::acosf( std::min( 1.f, std::fabsf( tr.m_plane.m_normal.m_z ) ) ) ) ) );
}

void n_wall_climb::impl_t::on_create_move( c_user_cmd* cmd )
{
	show_wall_slope( );
	m_viz.valid = false;

	if ( const unsigned long long now = GetTickCount64( ); now >= s_log_next ) {
		s_log_next = now + 1000ull;
		if ( s_count[ wc_ticks ] || s_count[ wc_yield ] || s_count[ wc_ramp ] || s_count[ wc_skip ] )
			botox_dbg_log( "WC: land=%d flip=%d pinc=%d hold=%d park=%d keys=%d along=%d own=%d leave=%d aa=%d exit=%d/%d far=%d rise=%d scut=%d cut=%d div=%d/%d stomp=%d yield=%d ramp=%d skip=%d jump back=%d strip=%d as=%d miss=%d pk=%d away=%d robust=%d spot=%d/%d hland=%d low=%d lhang=%d seam=%d/%d pflip=%d steer=%d/%d/%d ssims=%d pre=%d/%d wig=%d holda=%d free=%d/%d xmem=%d glue=%d cmiss=%d/%d/%d fol=%d/%d/%d/%d mgn=%d flush=%d dith=%d fall=%d ticks=%d sims=%d us=%lld worst=%lld",
			               s_count[ wc_land ], s_count[ wc_flip ], s_count[ wc_pin_catch ], s_count[ wc_hold ], s_count[ wc_park ], s_count[ wc_keys ],
			               s_count[ wc_along ], s_count[ wc_own ], s_count[ wc_leave ], s_count[ wc_aa_leave ], s_count[ wc_exit ], s_count[ wc_exit_none ], s_count[ wc_far ],
			               s_count[ wc_rise ], s_count[ wc_scan_cut ], s_count[ wc_cut ], s_count[ wc_div ], s_count[ wc_div_stomp ], s_count[ wc_stomp ], s_count[ wc_yield ], s_count[ wc_ramp ], s_count[ wc_skip ],
			               s_count[ wc_jump_back ], s_count[ wc_jump_strip ], s_count[ wc_as_take ], s_count[ wc_pin_miss ], s_count[ wc_park_keep ], s_count[ wc_away ], s_count[ wc_robust ], s_count[ wc_spot ], s_count[ wc_spot_sims ], s_count[ wc_hold_land ], s_count[ wc_low ], s_count[ wc_leave_hang ], s_count[ wc_seam ], s_count[ wc_seam_park ], s_count[ wc_pin_flip ], s_count[ wc_st_job ], s_count[ wc_st_pick ], s_count[ wc_st_tick ], s_count[ wc_st_sims ], s_count[ wc_st_pre ], s_count[ wc_st_pre_drop ], s_count[ wc_wig ], s_count[ wc_hold_along ], s_count[ wc_free ], s_count[ wc_frozen ], s_count[ wc_exit_mem ], s_count[ wc_unglue ], s_count[ wc_cmiss_land ], s_count[ wc_cmiss_flip ], s_count[ wc_cmiss_pinc ], s_count[ wc_commit ], s_count[ wc_follow ], s_count[ wc_follow_land ], s_count[ wc_follow_off ], s_count[ wc_margin ], s_count[ wc_flush ], s_count[ wc_dither ], s_count[ wc_fall_land ], s_count[ wc_ticks ], s_count[ wc_sims ], s_us,
			               s_us_worst );
		for ( int& c : s_count )
			c = 0;
		s_us = s_us_worst = 0ll;
	}

	c_base_entity* const local = g_ctx.m_local;
	// online the client keeps its own START while the server END is < 0.0625u off ( cl_pred_optimize 2 ): flush parks / lip windows are
	// sub-ulp, so key held = full re-predict off every snapshot ( air stuck / tb do the same )
	g_prediction.sync_arm( n_prediction::impl_t::k_sync_wc, cmd && local && local->is_alive( ) && GET_VARIABLE( g_variables.m_wall_climb, bool ) &&
	                                                            g_input.check_input( &GET_VARIABLE( g_variables.m_wall_climb_key, key_bind_t ) ) );
	if ( !cmd || !local || !local->is_alive( ) || !GET_VARIABLE( g_variables.m_wall_climb, bool ) || local->get_move_type( ) != move_type_walk ) {
		m_holding = false;
		return;
	}
	// the ground / jump reads below want this cmd's START: a feature before us may leave the entity on a sim END ( a sim that lands a
	// tick early would clear the jump hop mid hop = the low ledge rule off for a jump )
	g_prediction.restore_entity_to_predicted_frame( g_interfaces.m_prediction->m_commands_predicted - 1 );
	if ( local->get_flags( ) & fl_onground )
		m_ground_cmd = cmd->m_command_number, m_steer.valid = m_steer.steer = false;
	// fall grab ( 12-02 ): walked / slid off = no jump this hop, a lip under the floor you left is the catch ( the low ledge rule is for
	// jump hops ). jump = the key on a ground tick ( a stripped / pinned jump stays a jump hop ) or a rise past k_jump_vz. lab 3264 falls
	// along 4 walls: lip grabs 1479 -> 2197
	if ( local->get_flags( ) & fl_onground )
		m_ground_z = local->get_abs_origin( ).m_z, m_jump_hop = ( cmd->m_buttons & in_jump ) != 0;
	else if ( local->get_velocity( ).m_z > k_jump_vz )
		m_jump_hop = true;
	// key edge: 11-13 log, bind went up 2-5 ticks into every hop ( key held ), no input path drops a held key. vk + style + raw state name it
	auto& bind     = GET_VARIABLE( g_variables.m_wall_climb_key, key_bind_t );
	const bool key = g_input.check_input( &bind );
	static bool s_key = false;
	if ( key != s_key ) {
		s_key = key;
		const int vk = bind.m_key & 0xff;
		botox_dbg_log( "WC KEY: %s vk=%d style=%d state=%d seq=%u g=%d air=%d blocked=%d", key ? "down" : "up", bind.m_key, bind.m_key_style,
		               static_cast< int >( g_input.m_key_state[ vk ] ), g_input.m_release_seq[ vk ], ( local->get_flags( ) & fl_onground ) != 0,
		               cmd->m_command_number - m_ground_cmd, g_input.keys_blocked( ) ? 1 : 0 );
	}
	if ( !key ) {
		m_holding = false;
		return;
	}
	auto* const collideable = local->get_collideable( );
	if ( !collideable ) {
		m_holding = false;
		return;
	}

	const int frame = g_interfaces.m_prediction->m_commands_predicted - 1;
	g_prediction.restore_entity_to_predicted_frame( frame );
	const c_vector origin    = local->get_abs_origin( );
	const c_vector start_vel = local->get_velocity( );
	const bool on_ground     = ( local->get_flags( ) & fl_onground ) != 0;
	const bool start_ducking = ( local->get_flags( ) & fl_ducking ) != 0; /* WC T fd=: the hull you really have ( 12-01 log: d= is the key ) */
	const float friction     = std::max( local->get_surface_friction( ), 0.01f );
	const float stamina      = local->get_stamina( );
	const c_vector mins = collideable->get_obb_mins( ), maxs = collideable->get_obb_maxs( );
	if ( on_ground )
		m_ground_z = origin.m_z;
	// div: this START vs the END wc simmed for the cmd it sent last tick. stomped = a later feature rewrote that cmd
	if ( m_pred_cmd >= 0 && m_pred_cmd == cmd->m_command_number - 1 ) {
		const c_vector dp = origin - m_pred_org, dv = start_vel - m_pred_vel;
		if ( dp.length( ) > 1e-4f || dv.length( ) > 1e-3f ) {
			++s_count[ m_pred_stomped ? wc_div_stomp : wc_div ];
			static int s_div_logged = 0;
			if ( !m_pred_stomped && s_div_logged < 64 && ++s_div_logged )
				botox_dbg_log( "WC DIV: dorg=%.5f,%.5f,%.5f dvel=%.3f,%.3f,%.3f start g=%d vz=%.2f pred vz=%.2f", dp.m_x, dp.m_y, dp.m_z, dv.m_x, dv.m_y, dv.m_z,
				               on_ground, start_vel.m_z, m_pred_vel.m_z );
		}
	}
	m_pred_cmd = -1;
	const float pin         = g_prediction.get_engine_target_predict_z_velocity( );
	const auto pinned       = [ pin ]( const c_vector& v ) { return v.m_x == 0.f && v.m_y == 0.f && v.m_z == pin; };
	const bool start_pinned = !on_ground && pinned( start_vel );
	// cmiss: a catch the sim made that this START did not ( 11-05 log: 3 / 3 stand catches missed, 2 / 2 crouch lands real ). full floats =
	// fl_lab replay of that exact tick
	if ( m_ck_cmd >= 0 && m_ck_cmd == cmd->m_command_number - 1 && !( m_ck_kind == 3 ? on_ground || start_pinned : on_ground ) ) {
		++s_count[ m_ck_kind == 1 ? wc_cmiss_land : m_ck_kind == 2 ? wc_cmiss_flip : wc_cmiss_pinc ];
		static int s_ck_logged = 0;
		if ( s_ck_logged < 64 && ++s_ck_logged )
			botox_dbg_log( "WC CATCH MISS: %s%s at org=%.9g,%.9g,%.9g vel=%.9g,%.9g,%.9g fwd=%.9g side=%.9g yaw=%.9g duck=%d | next org=%.9g,%.9g,%.9g vel=%.9g,%.9g,%.9g",
			               m_ck_kind == 1 ? "land" : m_ck_kind == 2 ? "land_flip" : "pin_catch", m_stomp_cmd == m_ck_cmd ? " STOMPED" : "", m_ck_org.m_x, m_ck_org.m_y,
			               m_ck_org.m_z, m_ck_vel.m_x, m_ck_vel.m_y, m_ck_vel.m_z, m_ck_fwd, m_ck_side, m_ck_yaw, ( m_ck_buttons & in_duck ) != 0, origin.m_x, origin.m_y,
			               origin.m_z, start_vel.m_x, start_vel.m_y, start_vel.m_z );
	}
	m_ck_cmd = -1;
	c_trace_filter filter( local );
	const auto in_solid = [ & ]( const c_vector& o, const c_vector& lo, const c_vector& hi ) {
		trace_t tr{ };
		ray_t ray( o, o, lo, hi );
		g_interfaces.m_engine_trace->trace_ray( ray, mask_playersolid, &filter, &tr );
		return tr.m_start_solid;
	};
	// 11-05 lab P88: online drift 1..5 ulp into a face the hull sat flush on ( disp453 wall end brush ) = START in solid, every trace starts
	// solid, the engine zeroes vel each tick till CheckStuck ( ~1 s ). lab online: 195 / 1608 eps froze up to 137 ticks
	const bool start_solid = !on_ground && in_solid( origin, mins, maxs );
	// miss = server pinned what wc simmed free ( a freeze is no pin of a free park ). count only: the 10-07 park off till ground latch went
	// 11-05 ( pre robust park ). lab game P88 noise first 786 -> 917 ( +17% ), wiggle -25%, stuck 0 = 0; online 933 -> 951. exit memory
	// takes the pin loop it was for
	s_count[ wc_pin_miss ] += start_pinned && !start_solid && m_free_cmd == cmd->m_command_number - 1;
	m_free_cmd = -1;
	// exit memory ( lab P88 ): a pin exit try the server pinned again goes last this pin run. noise lab: crease pin, along -90 f30 simmed free
	// every tick, START pinned 31 ticks ( stuck runs 8 -> 0 )
	const int exit_prev = m_exit_cmd == cmd->m_command_number - 1 ? m_exit_sent : -1;
	if ( !start_pinned || m_wc_cmd != cmd->m_command_number - 1 )
		m_exit_bad = 0u;
	else if ( exit_prev >= 0 )
		m_exit_bad |= 1u << exit_prev;
	m_wc_cmd = cmd->m_command_number;

	trace_t wall_tr{ };
	// wall end corner ( disp wall + brush ) = the disp face, lips live there: the first axis hit parked flush on the brush ( lab P86 disp453
	// first 911 -> 951, the other walls same )
	const auto find_wall = [ & ]( const float reach, const bool count ) {
		bool found = false;
		trace_t pick{ };
		for ( int i = 0; i < 4; ++i ) {
			const float a = deg2rad( static_cast< float >( i * 90 ) );
			ray_t ray( origin, origin + c_vector( std::cosf( a ), std::sinf( a ), 0.f ) * reach, mins, maxs );
			g_interfaces.m_engine_trace->trace_ray( ray, mask_playersolid, &filter, &wall_tr );
			if ( !wall_tr.did_hit( ) )
				continue;
			if ( wall_tr.m_start_solid || ( wall_tr.m_hit_entity && wall_tr.m_hit_entity->is_player( ) ) ) {
				s_count[ wc_skip ] += count;
				continue;
			}
			if ( std::fabsf( wall_tr.m_plane.m_normal.m_z ) > k_wall_nz ) {
				s_count[ wc_ramp ] += count;
				continue;
			}
			if ( !found || wall_tr.m_disp_flags )
				pick = wall_tr, found = true;
			if ( wall_tr.m_disp_flags )
				break;
		}
		if ( found )
			wall_tr = pick;
		return found;
	};
	// pinned off the touch range ( an exit or your keys left a lip edge pin 0.18u out ): still exit it
	// in solid every trace starts solid = no wall seen ( before: return, your keys froze you till CheckStuck )
	bool far_pin = false, frozen = false;
	if ( !find_wall( k_contact, true ) ) {
		m_holding = false;
		if ( start_solid )
			frozen = true, ++s_count[ wc_frozen ];
		else if ( !start_pinned || !find_wall( k_pin_reach, false ) )
			return;
		else
			far_pin = true, ++s_count[ wc_far ];
	}
	// no yield to a pixel surf latch: wc parks flush, so crease pins come often and a latched ride hung you 27-34 ticks
	// ( 10-06 22:20 log ). pixel_surf yields to active( ) instead, it runs after wc
	if ( g_air_stuck_holding || HITGODA || HITGODA2 || HITGODA3 || g_texturebug.m_hit || g_texturebug.m_hs_hit || g_edgebug.m_found ||
	     edge_surf_latched( cmd ) || g_les_surf_owns ) {
		m_holding = false;
		++s_count[ wc_yield ];
		return;
	}
	// fireman has a ladder ( last tick's state, it runs after us ): a wc park on a ladder face latches it jumpless = 12 tick hang, a pin
	// eats the fall ( 10-07 21:07 log: every [fr] alien + 3 misses sat on WC park / PIN CATCH at nuke #3 ).
	// or this wall IS a ladder face: fireman bails on active( ), so touching one = fireman never got state to yield to ( 11-22 log: 200
	// WC T ticks on the face, 0 [fr] lines )
	// 11-30 log ( mirage ladder #0, corner ): wall_tr = first axis hit = the side wall, ladder face 30u ahead at 284 u/s, 0 [fr] lines,
	// 480 u/s landing. ladder ahead along xy vel ( 0.25 s, min 32u ) or within 32u on an axis = fireman's catch
	const auto ladder_near = [ & ]( float& dist ) {
		const float h = start_vel.length_2d( );
		c_vector dirs[ 5 ] = { { 1.f, 0.f, 0.f }, { 0.f, 1.f, 0.f }, { -1.f, 0.f, 0.f }, { 0.f, -1.f, 0.f }, { 0.f, 0.f, 0.f } };
		float reach[ 5 ] = { 32.f, 32.f, 32.f, 32.f, std::max( h * 0.25f, 32.f ) };
		const int n = h > 1.f ? 5 : 4;
		if ( h > 1.f )
			dirs[ 4 ] = c_vector( start_vel.m_x / h, start_vel.m_y / h, 0.f );
		for ( int i = 0; i < n; ++i ) {
			trace_t tr{ };
			ray_t ray( origin, origin + dirs[ i ] * reach[ i ], mins, maxs );
			g_interfaces.m_engine_trace->trace_ray( ray, mask_playersolid & ~e_contents::contents_playerclip, &filter, &tr );
			if ( tr.did_hit( ) && !tr.m_start_solid && tr.m_plane.m_normal.m_z < 0.7f && botox_is_ladder_trace( tr ) ) {
				dist = tr.m_fraction * reach[ i ];
				return true;
			}
		}
		return false;
	};
	const auto& fr = g_movement.m_fireman_data;
	float ladder_dist = -1.f;
	static int s_ladder_log_cmd = -1;
	if ( GET_VARIABLE( g_variables.m_fire_man, bool ) && g_input.check_input( &GET_VARIABLE( g_variables.m_fire_man_key, key_bind_t ) ) &&
	     ( fr.is_ladder || fr.owns_cmd || fr.yaw_valid || fr.ladder_lock || fr.drop_in_lock || fr.launch_ticks > 0 || botox_is_ladder_trace( wall_tr ) ||
	       ( !on_ground && ladder_near( ladder_dist ) ) ) ) {
		if ( ladder_dist >= 0.f && s_ladder_log_cmd != cmd->m_command_number - 1 )
			botox_dbg_log( "[fr] wc yield ladder near d=%.0f h=%.0f vz=%.0f", ladder_dist, start_vel.length_2d( ), start_vel.m_z );
		s_ladder_log_cmd = ladder_dist >= 0.f ? cmd->m_command_number : -1;
		m_holding = false;
		++s_count[ wc_yield ];
		return;
	}
	if ( !on_ground )
		m_active_cmd = cmd->m_command_number;
	// air stuck on the same key publishes a wall hug every air tick by a wall, pin or not: only a catch takes the cmd from it
	const bool as_steers    = g_air_stuck_owns_cmd;
	const c_user_cmd as_cmd = *cmd;
	const c_vector wall_n   = wall_tr.m_plane.m_normal;
	const bool disp_wall    = wall_tr.m_disp_flags != 0;
	const float wall_yaw    = rad2deg( std::atan2f( -wall_n.m_y, -wall_n.m_x ) );

	static auto sv_airaccelerate = g_interfaces.m_convar->find_var( "sv_airaccelerate" );
	static auto sv_jump_impulse  = g_interfaces.m_convar->find_var( "sv_jump_impulse" );
	static auto sv_gravity       = g_interfaces.m_convar->find_var( "sv_gravity" );
	const float airaccel = std::max( sv_airaccelerate ? sv_airaccelerate->get_float( ) : 12.f, 0.1f );
	const float ipt      = g_interfaces.m_global_vars_base->m_interval_per_tick;

	const c_user_cmd keys = *cmd;
	const bool user_duck  = ( keys.m_buttons & in_duck ) != 0;
	// pin catch off ( default, 11-05 "stuck on vertical seams, loses all speed" ): no pin + hold till the lip anywhere ( lab pin_look 0, online
	// sub grid P90 first 253 -> 232, rows 345 -> 322, hang 637 -> 0 ticks, pin catch xy lost 6508 -> 0 )
	const bool pin_catch_on = GET_VARIABLE( g_variables.m_wall_climb_pin_catch, bool );
	// leave = your raw keys: auto align's fix_air_stucks push off the wall lost the park / wall ( 10-07 replay 5 -> 9 / 21 )
	c_user_cmd you     = keys;
	you.m_forward_move  = g_movement.m_user_forward_move_raw;
	you.m_side_move     = g_movement.m_user_side_move_raw;
	const bool you_leave = wish_leaves_wall( you, wall_n );

	n_tick::c_sim_budget budget{ };
	budget.start( k_time_share, n_tick::engine_interval( ), n_tick::search_wc );
	int sims = 0, commit_end = 0;
	bool cut = false, was_cut = false, free_sent = false;
	const char* branch = "-";
	const auto read_out = [ & ]( sim_out_t& out ) {
		out.m_origin = local->get_abs_origin( );
		out.m_vel    = local->get_velocity( );
		out.m_flags  = local->get_flags( );
	};
	// engine order like tb pred_simulate: a tick's leaf list bounds come from the previous move's max speed ( m_real_max_speed after
	// a restore ), full think. lean + 0 bounds sims landed lips the engine then missed ( 10-06 22:50 log: 11/37 catches, 8 tick hover )
	float bounds = g_prediction.m_real_max_speed;
	const auto restore = [ & ]( ) {
		g_prediction.restore_entity_to_predicted_frame( frame );
		bounds = g_prediction.m_real_max_speed;
	};
	const auto step = [ & ]( c_user_cmd c ) {
		g_prediction.m_bounds_max_speed = bounds;
		g_prediction.begin( local, &c );
		g_prediction.end( local );
		bounds                          = g_prediction.m_last_max_speed;
		g_prediction.m_bounds_max_speed = 0.f;
		n_tb::s_pred_dirty              = true;
	};
	// chain = next tick from wherever the last sim left the entity ( air_stuck pin count does the same )
	const auto chain = [ & ]( c_user_cmd c, sim_out_t& out ) {
		if ( sims >= commit_end && ( cut || ( sims > 0 && budget.expired( ) ) ) ) {
			cut = was_cut = true;
			return false;
		}
		step( c );
		read_out( out );
		++sims;
		return true;
	};
	const auto sim = [ & ]( const c_user_cmd& c, sim_out_t& out ) {
		if ( sims >= commit_end && ( cut || ( sims > 0 && budget.expired( ) ) ) ) {
			cut = was_cut = true;
			return false;
		}
		restore( );
		return chain( c, out );
	};
	// SetupMove reads GetAbsVelocity ( prediction.cpp:781 ): a velocity write needs EFL_DIRTY_ABSVELOCITY or the sim runs the old one
	const auto set_vel = [ & ]( const c_vector& v ) {
		local->get_velocity( ) = v;
		if ( int& eflags = local->get_eflags( ); reinterpret_cast< std::uintptr_t >( &eflags ) != reinterpret_cast< std::uintptr_t >( local ) )
			eflags |= 1 << 12;
	};
	const auto slowed = [ & ]( const c_vector& v ) {
		if ( !GET_VARIABLE( g_variables.m_wall_climb_prevent_slow, bool ) )
			return false;
		const float old_xy = start_vel.length_2d( );
		return old_xy > k_slow_xy && v.length_2d( ) / old_xy < k_slow_ratio;
	};
	const auto with = [ & ]( const float yaw, const float fwd, const bool duck ) {
		c_user_cmd c     = keys;
		c.m_buttons      = duck ? ( c.m_buttons | in_duck ) : ( c.m_buttons & ~in_duck );
		c.m_forward_move = fwd;
		c.m_side_move    = 0.f;
		move_fix_to_yaw( yaw, c );
		return c;
	};
	const auto send = [ & ]( const c_user_cmd& c ) {
		cmd->m_forward_move = c.m_forward_move;
		cmd->m_side_move    = c.m_side_move;
		cmd->m_buttons      = c.m_buttons;
	};
	// flush rung ( k_flush_ends ). + = into the face; k = u/s one wish unit adds in a stance, read off an away sim ( the face never clips it )
	const float fr_vn  = -( start_vel.m_x * wall_n.m_x + start_vel.m_y * wall_n.m_y );
	const float fr_cal = std::max( k_flush_calib, -4.f * fr_vn );
	const float fr_acc = airaccel * ipt * friction;
	const bool fr_on   = !disp_wall && fr_cal <= k_flush_wish;
	const bool fr_y    = std::fabsf( wall_n.m_y ) >= std::fabsf( wall_n.m_x );
	const float fr_at  = std::fabsf( fr_y ? origin.m_y : origin.m_x );
	const float fr_u   = ( std::nextafterf( fr_at, FLT_MAX ) - fr_at ) * std::fabsf( fr_y ? wall_n.m_y : wall_n.m_x );
	const auto flush_k = [ & ]( const sim_out_t& away ) { return ( fr_vn + away.m_vel.m_x * wall_n.m_x + away.m_vel.m_y * wall_n.m_y ) / fr_cal; };
	// wish along wall_yaw that ends the hull end_gap off the face this tick, FLT_MAX = out of reach. addspeed caps a press with / against
	// the speed you already have on that axis
	const auto flush_wish = [ & ]( const bool duck, const float k, const double end_gap ) {
		const float dv = static_cast< float >( ( face_gap_d( origin, wall_n, wall_tr.m_plane.m_distance, duck ) - end_gap ) / ipt ) - fr_vn;
		const float w  = dv >= 0.f ? std::max( dv / k, fr_vn > 0.f ? ( fr_vn + dv ) * fr_acc / k : 0.f )
		                           : -std::max( -dv / k, fr_vn < 0.f ? ( -fr_vn - dv ) * fr_acc / k : 0.f );
		return std::fabsf( w ) * k > k_flush_wish * fr_acc ? FLT_MAX : w;
	};
	// entity sits on the state to hold from
	const auto hold_lands = [ & ]( const c_user_cmd& hold ) {
		for ( int k = 0; k < k_hold_ticks; ++k ) {
			sim_out_t q{ };
			if ( !chain( hold, q ) )
				return false;
			if ( q.m_flags & fl_onground )
				return q.m_origin.m_z > m_ground_z + k_land_above;
		}
		return false;
	};
	// first try that stays unpinned for k_exit_look ticks of your keys ( a one tick unpin that re-pins = staircase ), else first unpin
	const auto exit_pin = [ & ]( ) {
		const float r  = deg2rad( wall_yaw + 90.f );
		// too slow to read a side ( a pinned START is xy 0 ) = your raw along wish's side: a fixed + shove fought a strafe the other way,
		// your keys pushed back into the seam, pin, shove = side to side on the seam ( lab P73 / P79 exit_wish )
		float wx, wy;
		world_wish( you.m_view_point.m_y, you.m_forward_move, you.m_side_move, wx, wy );
		const float vd = std::cosf( r ) * start_vel.m_x + std::sinf( r ) * start_vel.m_y, wd = std::cosf( r ) * wx + std::sinf( r ) * wy;
		const float sg = start_vel.length_2d( ) >= k_pin_sign_xy ? ( vd < 0.f ? -1.f : 1.f ) : wd < 0.f ? -1.f : 1.f;
		const c_user_cmd tries[ ] = { keys, with( wall_yaw + sg * 90.f, 30.f, user_duck ), with( wall_yaw - sg * 90.f, 30.f, user_duck ),
			                          with( wall_yaw, -5.f, user_duck ), with( wall_yaw, -450.f, user_duck ) };
		// exit memory: tries the server pinned again go last; a failed along shove sends the other side last too ( it flipped you side to
		// side on the seam: lab noise wiggle 1466 -> 1345 )
		const unsigned last = m_exit_bad | ( ( m_exit_bad & 6u ) ? 6u : 0u );
		int order[ 5 ], no = 0;
		for ( unsigned pass = 0u; pass < 2u; ++pass )
			for ( int i = 0; i < 5; ++i )
				if ( ( ( last >> i ) & 1u ) == pass )
					order[ no++ ] = i;
		s_count[ wc_exit_mem ] += last != 0u;
		int pick = -1, first = -1;
		for ( int oi = 0; oi < 5 && pick < 0; ++oi ) {
			const int i = order[ oi ];
			sim_out_t o{ };
			if ( !sim( tries[ i ], o ) )
				break;
			if ( pinned( o.m_vel ) || slowed( o.m_vel ) )
				continue;
			if ( first < 0 )
				first = i;
			bool clean = true;
			for ( int k = 0; k < k_exit_look && clean && !( o.m_flags & fl_onground ); ++k ) {
				if ( !chain( keys, o ) )
					break;
				clean = !pinned( o.m_vel );
			}
			if ( clean )
				pick = i;
		}
		if ( pick < 0 )
			pick = first;
		if ( pick < 0 ) {
			++s_count[ wc_exit_none ];
			return;
		}
		send( tries[ pick ] );
		free_sent   = true;
		m_exit_sent = pick, m_exit_cmd = cmd->m_command_number;
		++s_count[ wc_exit ];
	};

	// spot ( ground, no jump ): the catch depends on where along the wall you jump ( lab: same wall 5% vs 85% a few u apart ). replay one
	// hop per spot ( 0, +-2, +-4 .. reach ) with your keys + a lite wc ( 0 + 5e-4 .. 0.032 F x2 both stances, land / tightest park ), sliced
	// over ground ticks in snapshot slots 62 / 63, then walk you there along the wall. lab ( fl_lab P64 as predictor ): reach 16 first
	// catches +20%, 32 +34%. your own along wish = no spot ( you walk on purpose )
	const auto spot = [ & ]( ) {
		auto& j          = m_spot;
		const float reach = static_cast< float >( std::clamp( GET_VARIABLE( g_variables.m_wall_climb_spot_reach, int ), 0, 32 ) );
		const c_vector t( wall_n.m_y, -wall_n.m_x, 0.f );
		float rx, ry;
		world_wish( keys.m_view_point.m_y, g_movement.m_user_forward_move_raw, g_movement.m_user_side_move_raw, rx, ry );
		const float rl = std::sqrtf( rx * rx + ry * ry );
		if ( reach < k_spot_step || user_duck || g_prediction.snapshot_slots( ) <= k_spot_slot_roll ||
		     ( rl > 0.f && std::fabsf( rx * t.m_x + ry * t.m_y ) > k_leave_cos * rl ) ) {
			j.valid = false;
			return false;
		}
		const c_vector off = origin - j.base;
		if ( !j.valid || j.reach != reach || j.n.m_x * wall_n.m_x + j.n.m_y * wall_n.m_y < 0.999f || std::fabsf( off.m_z ) > 1.f ||
		     std::fabsf( off.m_x * wall_n.m_x + off.m_y * wall_n.m_y ) > 1.f || std::fabsf( off.m_x * t.m_x + off.m_y * t.m_y ) > reach + k_spot_step ) {
			restore( );
			j = { };
			if ( !g_prediction.snapshot_save( k_spot_slot_base ) )
				return false;
			j.valid = true, j.base = origin, j.n = wall_n, j.reach = reach;
			j.count = std::min( 33, 1 + 2 * static_cast< int >( reach / k_spot_step ) );
		}
		const float F        = k_hull_step / ( ipt * airaccel * ipt * friction );
		const float floor_z  = j.base.m_z;
		const auto at_idx    = [ & ]( const int i ) { return ( i & 1 ? 1.f : -1.f ) * k_spot_step * static_cast< float >( ( i + 1 ) / 2 ); };
		const auto load      = [ & ]( const int slot ) {
			g_prediction.snapshot_load( slot );
			bounds = g_prediction.m_real_max_speed;
		};
		// pick ( lab spot_pick rule 3 ): a catching spot with the most catching 2u neighbours, ties nearest to `at`. the top score alone was a
		// knife edge the walk misses by a hair ( lab W eps reach 16 first 1209 -> 1238, reach 32 983 -> 1370 with the rest replay )
		const auto idx_of  = [ & ]( const float o ) {
			const int k = static_cast< int >( std::lround( std::fabsf( o ) / k_spot_step ) );
			return k == 0 ? 0 : o > 0.f ? 2 * k - 1 : 2 * k;
		};
		const auto catches = [ & ]( const int i ) { return i >= 0 && i < j.idx && j.score[ i ] > 0; };
		const auto wide    = [ & ]( const int i ) { return catches( idx_of( at_idx( i ) - k_spot_step ) ) + catches( idx_of( at_idx( i ) + k_spot_step ) ); };
		const auto pick    = [ & ]( const float at ) {
			int best = -1;
			for ( int i = 0; i < j.idx; ++i )
				if ( catches( i ) && ( best < 0 || wide( i ) > wide( best ) ||
				                       ( wide( i ) == wide( best ) && std::fabsf( at_idx( i ) - at ) < std::fabsf( at_idx( best ) - at ) ) ) )
					best = i;
			return best;
		};
		const auto finish = [ & ]( const int score ) {
			j.score[ j.idx ] = score;
			j.rolling        = false;
			if ( ++j.idx >= j.count ) {
				j.done = true;
				const int best = pick( 0.f );
				botox_dbg_log( "WC SPOT: n=%d best=%+.0f score=%d wide=%d here=%d sims=%d slices=%d z=%.2f wall=%.2f,%.2f", j.count, best >= 0 ? at_idx( best ) : 0.f,
				               best >= 0 ? j.score[ best ] : 0, best >= 0 ? wide( best ) : -1, j.score[ 0 ], j.sims, j.slices, floor_z, wall_n.m_x, wall_n.m_y );
			}
		};
		++j.slices;
		while ( !j.done && !budget.cannot_fit( ( sims ? budget.used_us( ) / sims : 40ll ) * k_spot_tick_sims ) ) {
			if ( !j.rolling ) {
				load( k_spot_slot_base );
				const c_vector o = j.base + t * at_idx( j.idx );
				trace_t tr{ };
				ray_t path( j.base, o, mins, maxs );
				g_interfaces.m_engine_trace->trace_ray( path, mask_playersolid, &filter, &tr );
				trace_t gr{ };
				ray_t down( o, o - c_vector( 0.f, 0.f, 2.f ), mins, maxs );
				g_interfaces.m_engine_trace->trace_ray( down, mask_playersolid, &filter, &gr );
				if ( tr.m_start_solid || tr.m_fraction < 1.f || gr.m_start_solid || gr.m_fraction >= 1.f || gr.m_plane.m_normal.m_z < 0.7f ) {
					finish( -1 );
					continue;
				}
				local->set_abs_origin( o );
				local->get_origin( ) = o;
				// replay at rest along the wall: you jump after the walk there, not with the along speed the job started on ( lab FL_SPOTV0:
				// W eps first 982 -> 1209, rows 1763 -> 2303 )
				c_vector v     = local->get_velocity( );
				const float va = v.m_x * t.m_x + v.m_y * t.m_y;
				v.m_x -= t.m_x * va, v.m_y -= t.m_y * va;
				set_vel( v );
				c_user_cmd jc = keys;
				jc.m_buttons |= in_jump;
				step( jc );
				++sims, ++j.sims;
				if ( ( local->get_flags( ) & fl_onground ) || !g_prediction.snapshot_save( k_spot_slot_roll ) ) {
					finish( 0 );
					continue;
				}
				j.rolling = true, j.ticks = 0;
				continue;
			}
			int score       = -2;
			float best_d    = FLT_MAX;
			c_user_cmd pick = keys;
			bool held[ 2 ]  = { };
			for ( float m = 0.f; m <= 0.032f && score < 0; m = m > 0.f ? m * 2.f : 5e-4f )
				for ( int pass = 0; pass < 2 && score < 0; ++pass ) {
					if ( pass && !GET_VARIABLE( g_variables.m_wall_climb_duck, bool ) )
						continue;
					const bool duck    = pass ? !user_duck : user_duck;
					const c_user_cmd c = with( wall_yaw, m * F / ( duck ? 0.34f : 1.f ), duck );
					load( k_spot_slot_roll );
					step( c );
					++sims, ++j.sims;
					sim_out_t o{ };
					read_out( o );
					// pin catch ( wc's own ): a pin whose zero hold lands over the floor is a climb, not a sticky spot ( lab FL_SPOTPIN W eps 1238 -> 1324 ).
					// first pin per stance a tick only ( pinned ends = one state ), so a pass stays <= 16 + 2 x k_spot_pin_hold sims
					if ( !( o.m_flags & fl_onground ) && pinned( o.m_vel ) && !held[ pass ] && pin_catch_on ) {
						held[ pass ]        = true;
						const c_user_cmd hc = with( wall_yaw, 0.f, duck );
						for ( int k = 0; k < k_spot_pin_hold && !( o.m_flags & fl_onground ); ++k ) {
							step( hc );
							++sims, ++j.sims;
							read_out( o );
						}
						if ( ( o.m_flags & fl_onground ) && o.m_origin.m_z > floor_z + k_spot_rise )
							score = 1000 + static_cast< int >( o.m_origin.m_z - floor_z );
						continue;
					}
					if ( o.m_flags & fl_onground ) {
						if ( o.m_origin.m_z > floor_z + k_spot_rise )
							score = 1000 + static_cast< int >( o.m_origin.m_z - floor_z );
					} else if ( !pass && !pinned( o.m_vel ) && face_d( o.m_origin, wall_n ) < best_d )
						best_d = face_d( o.m_origin, wall_n ), pick = c;
				}
			if ( score < 0 ) {
				load( k_spot_slot_roll );
				step( pick );
				++sims, ++j.sims;
				sim_out_t o{ };
				read_out( o );
				if ( o.m_flags & fl_onground )
					score = o.m_origin.m_z > floor_z + k_spot_rise ? 1000 + static_cast< int >( o.m_origin.m_z - floor_z ) : 0;
				else if ( pinned( o.m_vel ) || ++j.ticks >= k_spot_ticks || !g_prediction.snapshot_save( k_spot_slot_roll ) )
					score = 0; /* a pin here = a sticky spot */
			}
			if ( score >= 0 )
				finish( score );
		}
		s_count[ wc_spot_sims ] += j.sims;
		// walk to the pick so far ( ties: nearest to where you are )
		const c_vector rel = origin - j.base;
		const float here   = rel.m_x * t.m_x + rel.m_y * t.m_y;
		cut                = false;
		commit_end         = sims + static_cast< int >( std::size( k_spot_along ) );
		const int best = pick( here );
		if ( best < 0 || std::fabsf( at_idx( best ) - here ) <= k_spot_snap )
			return false;
		const float target = at_idx( best );
		float wx, wy;
		world_wish( keys.m_view_point.m_y, keys.m_forward_move, keys.m_side_move, wx, wy );
		const float in_amt = std::max( 0.f, -( wx * wall_n.m_x + wy * wall_n.m_y ) );
		const float yr = deg2rad( keys.m_view_point.m_y ), cy = std::cosf( yr ), sy = std::sinf( yr );
		float best_cost = FLT_MAX;
		c_user_cmd walk = keys;
		for ( const float a : k_spot_along ) {
			const float x = -wall_n.m_x * in_amt + t.m_x * a, y = -wall_n.m_y * in_amt + t.m_y * a;
			c_user_cmd c     = keys;
			c.m_forward_move = x * cy + y * sy;
			c.m_side_move    = x * sy - y * cy;
			sim_out_t o{ };
			if ( !sim( c, o ) )
				break;
			const c_vector d  = o.m_origin - j.base;
			const float cost = std::fabsf( d.m_x * t.m_x + d.m_y * t.m_y + ( o.m_vel.m_x * t.m_x + o.m_vel.m_y * t.m_y ) * ipt * k_spot_look - target );
			if ( cost < best_cost )
				best_cost = cost, walk = c;
		}
		if ( best_cost == FLT_MAX )
			return false;
		send( walk );
		++s_count[ wc_spot ];
		branch = "spot";
		return true;
	};

	// steer to seam ( lab P76 ): where along the wall a lip catches decides the climb ( spot: same wall 5% vs 85% a few u apart ), and in
	// the air one tick of along wish sets the along speed anywhere in +-30. job = your path + along targets nearest first, each replayed
	// from the first air tick with the steer from k_steer_delay on, first lander wins. lab full grid noise 1: first 2359 -> 2520, rows 3066 -> 3379
	const auto steer_wish = [ & ]( const c_user_cmd& base, const c_vector& v, const float target, const float fr ) {
		const c_vector& t = m_steer.t;
		const float need  = target - ( v.m_x * t.m_x + v.m_y * t.m_y ), sg = need < 0.f ? -1.f : 1.f;
		const float w     = std::min( std::max( std::fabsf( need ) / ( airaccel * ipt * fr ), sg * target ), k_steer_wish );
		c_user_cmd c      = base;
		c.m_forward_move  = w / ( ( c.m_buttons & in_duck ) ? 0.34f : 1.f );
		c.m_side_move     = 0.f;
		move_fix_to_yaw( rad2deg( std::atan2f( t.m_y * sg, t.m_x * sg ) ), c );
		return c;
	};
	const auto steer_air = [ & ]( ) {
		auto& j = m_steer;
		if ( !j.valid || !GET_VARIABLE( g_variables.m_wall_climb_seam_steer, bool ) || cmd->m_command_number < j.start_cmd + k_steer_delay )
			return false;
		if ( !j.decided ) {
			j.decided = true;
			j.steer   = j.base >= 0 && j.best > j.base;
			j.steer_left = k_steer_max;
			// a replay landed ( yours or a target's ): follow it to the end of the hop
			j.commit = j.steer || j.base > 0;
			s_count[ wc_st_pick ] += j.steer;
			s_count[ wc_commit ] += j.commit && !j.off;
			botox_dbg_log( "WC STEER: base=%d best=%d target=%.0f along=%.2f cand=%d/%d done=%d sims=%d z=%.2f n=%.2f,%.2f commit=%d off=%d", j.base, j.best, j.target, j.cur,
			               j.cand, j.count, j.done, j.sims, origin.m_z, wall_n.m_x, wall_n.m_y, j.commit, j.off );
		}
		if ( !j.steer || j.steer_left <= 0 || start_pinned || m_holding || you_leave || as_steers || far_pin || frozen )
			return false;
		if ( std::fabsf( start_vel.m_x * j.t.m_x + start_vel.m_y * j.t.m_y - j.target ) <= k_steer_done ) {
			j.steer = false;
			return false;
		}
		--j.steer_left;
		send( steer_wish( keys, start_vel, j.target, friction ) );
		++s_count[ wc_st_tick ];
		branch = "steer";
		return true;
	};
	const auto steer_job = [ & ]( ) {
		auto& j        = m_steer;
		const bool jd  = ( j.buttons & in_duck ) != 0;
		const auto job_keys = [ & ]( ) {
			c_user_cmd c       = keys;
			c.m_view_point.m_y = j.yaw;
			c.m_forward_move   = j.fwd;
			c.m_side_move      = j.side;
			c.m_buttons        = j.buttons;
			return c;
		};
		const auto press = [ & ]( const float yaw, const float fwd ) {
			c_user_cmd c     = job_keys( );
			c.m_forward_move = fwd;
			c.m_side_move    = 0.f;
			move_fix_to_yaw( yaw, c );
			return c;
		};
		const auto load = [ & ]( const int slot ) {
			g_prediction.snapshot_load( slot );
			bounds = g_prediction.m_real_max_speed;
		};
		// lab touch_wall: 4 axis hull traces k_contact out, walls only
		const auto touch_at = [ & ]( const c_vector& o, c_vector& n ) {
			const c_vector lo = collideable->get_obb_mins( ), hi = collideable->get_obb_maxs( );
			bool found = false;
			for ( int i = 0; i < 4; ++i ) {
				const float a = deg2rad( static_cast< float >( i * 90 ) );
				trace_t tr{ };
				ray_t ray( o, o + c_vector( std::cosf( a ), std::sinf( a ), 0.f ) * k_contact, lo, hi );
				g_interfaces.m_engine_trace->trace_ray( ray, mask_playersolid, &filter, &tr );
				if ( !tr.did_hit( ) || tr.m_start_solid || std::fabsf( tr.m_plane.m_normal.m_z ) > k_wall_nz || ( found && !tr.m_disp_flags ) )
					continue;
				n     = tr.m_plane.m_normal;
				found = true;
				if ( tr.m_disp_flags )
					return true;
			}
			return found;
		};
		const auto finish = [ & ]( const int score ) {
			j.rolling = false;
			if ( j.cand < 0 )
				j.base = score;
			else if ( score > j.base && score > j.best )
				j.best = score, j.target = j.order[ j.cand ];
			if ( j.cand < 0 ? score > 0 : j.best > j.base )
				j.done = true;
			else if ( ++j.cand >= j.count )
				j.done = true;
		};
		const auto score_of = [ & ]( const float z ) { return z > m_ground_z + k_spot_rise ? 1000 + static_cast< int >( z - m_ground_z ) : 0; };
		int used = 0;
		while ( !j.done && used < k_steer_tick_sims && !budget.cannot_fit( ( sims + used ? budget.used_us( ) / ( sims + used ) : 40ll ) * ( 6 + k_reserve_sims ) ) ) {
			if ( !j.rolling )
				j.rolling = true, j.tick = 0, j.left = j.cand >= 0 ? k_steer_max : 0;
			const int slot = j.tick ? k_spot_slot_roll : k_spot_slot_base;
			load( slot );
			sim_out_t st{ };
			read_out( st );
			const float fr     = std::max( local->get_surface_friction( ), 0.01f );
			const float target = j.cand >= 0 ? j.order[ j.cand ] : 0.f;
			c_user_cmd c       = job_keys( );
			c_vector n{ };
			if ( j.left > 0 && j.tick >= k_steer_delay && std::fabsf( st.m_vel.m_x * j.t.m_x + st.m_vel.m_y * j.t.m_y - target ) > k_steer_done ) {
				--j.left;
				c = steer_wish( c, st.m_vel, target, fr );
			} else {
				if ( j.tick >= k_steer_delay )
					j.left = 0;
				if ( st.m_vel.m_z > k_rise_vz ) {
					if ( touch_at( st.m_origin, n ) )
						c = press( rad2deg( std::atan2f( -n.m_y, -n.m_x ) ), 0.f );
				} else if ( touch_at( st.m_origin, n ) ) {
					// lab lite_tick, your stance: a land over the floor ends the replay, else the tightest free end
					const float wy = rad2deg( std::atan2f( -n.m_y, -n.m_x ) ), F = k_hull_step / ( ipt * airaccel * ipt * fr );
					float best_d   = FLT_MAX;
					int landed_at  = -1;
					for ( float m = 0.f; m <= 0.032f && landed_at < 0; m = m > 0.f ? m * k_steer_ratio : 5e-4f ) {
						const c_user_cmd pc = press( wy, m * F / ( jd ? 0.34f : 1.f ) );
						load( slot );
						step( pc );
						++used;
						sim_out_t o{ };
						read_out( o );
						if ( ( o.m_flags & fl_onground ) && o.m_origin.m_z > m_ground_z + k_land_above )
							landed_at = score_of( o.m_origin.m_z );
						else if ( !( o.m_flags & fl_onground ) && !pinned( o.m_vel ) && face_d( o.m_origin, n ) < best_d )
							best_d = face_d( o.m_origin, n ), c = pc;
					}
					if ( landed_at >= 0 ) {
						finish( landed_at );
						continue;
					}
				}
			}
			load( slot );
			step( c );
			++used;
			sim_out_t o{ };
			read_out( o );
			if ( o.m_flags & fl_onground )
				finish( score_of( o.m_origin.m_z ) );
			else if ( ( o.m_vel.m_z < 0.f && o.m_origin.m_z < m_ground_z + k_spot_rise ) || pinned( o.m_vel ) || ++j.tick >= k_steer_roll_ticks ||
			          !g_prediction.snapshot_save( k_spot_slot_roll ) )
				finish( 0 );
		}
		j.sims += used;
		s_count[ wc_st_sims ] += used;
	};

	// steer job: starts on the first air tick rising past k_rise_vz by the wall ( START = base slot ), runs before
	// the ladder: 11-03 online log 11 / 12 jobs never finished on the clock the ladder left ( ~95 sims a tick ). lab: a rising tick ladder
	// short 80..150 sims loses no catches, finished jobs first 267 -> 272, rows 374 -> 387
	// job START = base slot, saved by the caller
	const auto steer_init = [ & ]( const int start_cmd, const c_vector& v ) {
		auto& j     = m_steer;
		j           = { };
		j.valid     = true;
		j.start_cmd = start_cmd;
		j.t         = c_vector( wall_n.m_y, -wall_n.m_x, 0.f );
		j.cur       = v.m_x * j.t.m_x + v.m_y * j.t.m_y;
		j.fwd = keys.m_forward_move, j.side = keys.m_side_move, j.yaw = keys.m_view_point.m_y, j.buttons = keys.m_buttons;
		const float scale = std::clamp( GET_VARIABLE( g_variables.m_wall_climb_steer_scale, float ), 0.25f, 2.f );
		for ( const float tg : k_steer_targets )
			if ( std::fabsf( tg * scale - j.cur ) >= 1.f )
				j.order[ j.count++ ] = tg * scale;
		std::stable_sort( j.order, j.order + j.count, [ & ]( const float a, const float b ) { return std::fabsf( a - j.cur ) < std::fabsf( b - j.cur ); } );
		++s_count[ wc_st_job ];
	};
	// a job started on the jump tick ran off the predicted START: kept only if air tick 1 is that START and the job gates hold, else a fresh job
	if ( !on_ground && m_steer.valid && m_steer.pre ) {
		m_steer.pre = false;
		if ( cmd->m_command_number != m_steer.start_cmd || start_vel.m_z <= k_rise_vz || start_pinned || you_leave || far_pin || frozen || as_steers ||
		     ( origin - m_steer.pre_org ).length( ) > k_steer_pre_org || ( start_vel - m_steer.pre_vel ).length( ) > k_steer_pre_vel ) {
			m_steer.valid = false;
			++s_count[ wc_st_pre_drop ];
		} else
			++s_count[ wc_st_pre ];
	}
	if ( !on_ground && GET_VARIABLE( g_variables.m_wall_climb_seam_steer, bool ) && !m_steer.valid && cmd->m_command_number - m_ground_cmd == 1 &&
	     start_vel.m_z > k_rise_vz && !start_pinned && !you_leave && !far_pin && !frozen && !as_steers && g_prediction.snapshot_slots( ) > k_spot_slot_roll ) {
		restore( );
		if ( g_prediction.snapshot_save( k_spot_slot_base ) )
			steer_init( cmd->m_command_number, start_vel );
	}
	if ( !on_ground && m_steer.valid && !m_steer.done && cmd->m_command_number < m_steer.start_cmd + k_steer_delay && !start_pinned && !m_holding && !frozen )
		steer_job( );

	bool landed = false, held = false, jump_fix = false, freed = false;
	int catch_kind = 0; /* cmiss: 1 land, 2 land flip, 3 pin catch */
	// follow ( lab FL_SCOMMIT 2 + FL_SPEND, 11-07 "hit more almost flat seams" ): the replays fly their own step ( rising = zero press,
	// else 0 / 5e-4 / 4e-3 / 0.032 F your stance: a land, else the tightest free end ), the ladder after the steer flew another path past
	// the lip seam the replay found. so the job ticks and, once a replay landed, the rest of the hop send that step. off for the hop
	// when the server leaves that path ( pin, solid ) or you do ( leave, crouch, air stuck ). lab sub grid steer on: disp453 first 94 ->
	// 125, wallA 127 -> 146, disp585 58 -> 62; noise 81 / 104 / 52 -> 91 / 119 / 54; online 91 / 124 / 59 -> 97 / 142 / 60, stuck 0
	const auto follow_air = [ & ]( ) {
		auto& j = m_steer;
		if ( !j.valid || j.off || !GET_VARIABLE( g_variables.m_wall_climb_seam_steer, bool ) ||
		     ( cmd->m_command_number >= j.start_cmd + k_steer_delay && !j.commit ) )
			return false;
		if ( start_pinned || m_holding || you_leave || as_steers || far_pin || ( ( keys.m_buttons ^ j.buttons ) & in_duck ) ) {
			j.off = true;
			++s_count[ wc_follow_off ];
			return false;
		}
		++s_count[ wc_follow ];
		const bool jd = ( j.buttons & in_duck ) != 0;
		if ( start_vel.m_z > k_rise_vz ) {
			send( with( wall_yaw, 0.f, jd ) );
			branch = "follow";
			return true;
		}
		const float F = k_hull_step / ( ipt * airaccel * ipt * friction );
		cut           = false;
		commit_end    = sims + k_follow_rungs + 1 + static_cast< int >( std::size( k_flush_ends ) );
		// flush rung as a land probe: the replay's 4 rungs rarely end on the last float ( 13:21 log: 3 follow ticks passed a lip 1e-4+ off )
		if ( sim_out_t a{ }; fr_on && sim( with( wall_yaw, -fr_cal, jd ), a ) && !( a.m_flags & fl_onground ) && !pinned( a.m_vel ) )
			if ( const float k = flush_k( a ); k > 1e-3f )
				for ( const float e : k_flush_ends ) {
					const float w = flush_wish( jd, k, 0.5 * fr_u * e );
					sim_out_t o{ };
					if ( w == FLT_MAX )
						continue;
					const c_user_cmd c = with( wall_yaw, w, jd );
					if ( !sim( c, o ) )
						break;
					if ( o.m_origin.m_z > m_ground_z + k_land_above && ( o.m_flags & fl_onground ) ) {
						send( c );
						landed     = true;
						catch_kind = 1;
						++s_count[ wc_follow_land ];
						++s_count[ wc_flush ];
						branch = "follow_land";
						return true;
					}
				}
		float best_d  = FLT_MAX;
		c_user_cmd best{ };
		for ( float m = 0.f; m <= 0.032f; m = m > 0.f ? m * k_steer_ratio : 5e-4f ) {
			const c_user_cmd c = with( wall_yaw, m * F / ( jd ? 0.34f : 1.f ), jd );
			sim_out_t o{ };
			if ( !sim( c, o ) )
				break;
			if ( ( o.m_flags & fl_onground ) && o.m_origin.m_z > m_ground_z + k_land_above ) {
				send( c );
				landed     = true;
				catch_kind = 1;
				++s_count[ wc_follow_land ];
				branch = "follow_land";
				return true;
			}
			if ( !( o.m_flags & fl_onground ) && !pinned( o.m_vel ) && face_d( o.m_origin, wall_n ) < best_d )
				best_d = face_d( o.m_origin, wall_n ), best = c;
		}
		if ( best_d < FLT_MAX )
			send( best ), free_sent = true;
		branch = best_d < FLT_MAX ? "follow" : "follow_keys";
		return true;
	};
	const bool steered = !on_ground && !frozen && ( steer_air( ) || follow_air( ) );
	if ( frozen ) {
		s_count[ wc_follow_off ] += m_steer.valid && !m_steer.off;
		m_steer.off = true;
		// unfreeze: your wish rarely points out ( W into the wall pushed you in ), so directions nearest it first, 30 then full wish ( a fall
		// 0.24u into a disp lip ), the first that ends unpinned out of solid. lab online stuck runs 197 -> 0, longest pin 137 -> 2 ticks
		m_spot.valid = false;
		cut          = false;
		commit_end   = sims + static_cast< int >( std::size( k_free_wish ) * std::size( k_free_off ) );
		float wx, wy;
		world_wish( keys.m_view_point.m_y, keys.m_forward_move, keys.m_side_move, wx, wy );
		const float wyaw = wx * wx + wy * wy > 1.f ? rad2deg( std::atan2f( wy, wx ) ) : keys.m_view_point.m_y;
		float got_off = 0.f, got_wish = 0.f;
		for ( size_t w = 0; w < std::size( k_free_wish ) && !freed && !cut; ++w )
			for ( size_t k = 0; k < std::size( k_free_off ) && !freed; ++k ) {
				const c_user_cmd c = with( wyaw + k_free_off[ k ], k_free_wish[ w ] / ( user_duck ? 0.34f : 1.f ), user_duck );
				sim_out_t o{ };
				if ( !sim( c, o ) )
					break;
				if ( !pinned( o.m_vel ) && !in_solid( o.m_origin, collideable->get_obb_mins( ), collideable->get_obb_maxs( ) ) ) {
					send( c );
					freed = free_sent = true;
					got_off = k_free_off[ k ], got_wish = k_free_wish[ w ];
				}
			}
		s_count[ wc_free ] += freed;
		branch = freed ? "free" : "frozen";
		static int s_free_logged = 0;
		if ( s_free_logged < 64 && ++s_free_logged )
			botox_dbg_log( "WC FREE: %s off=%.0f wish=%.0f sims=%d org=%.4f,%.4f,%.4f vel=%.3f,%.3f,%.3f yaw=%.2f duck=%d", freed ? "out" : "none", got_off, got_wish, sims,
			               origin.m_x, origin.m_y, origin.m_z, start_vel.m_x, start_vel.m_y, start_vel.m_z, wyaw, user_duck );
	} else if ( !on_ground && !steered ) {
		m_spot.valid = false;
		const bool was_holding = m_holding;
		m_holding              = false;
		s_count[ wc_leave_hang ] += ( start_pinned || was_holding ) && you_leave;
		if ( ( start_pinned || was_holding ) && !you_leave && pin_catch_on ) {
			const bool hduck = was_holding ? ( m_hold_buttons & in_duck ) != 0 : user_duck;
			// lab P82 ( 11-05 "don't lose so much horizontal speed" ): a pin zeroes xy and the zero press hold hung there till the lip. your
			// keys minus the into face part keep your along wish ( ~30 u/s back in a tick ): held first when it lands with no pin on the way.
			// online grid: catches same, speed lost -29%, land xy +40%
			c_user_cmd along = keys;
			along.m_buttons  = hduck ? ( keys.m_buttons | in_duck ) : ( keys.m_buttons & ~in_duck );
			float awx, awy;
			world_wish( keys.m_view_point.m_y, keys.m_forward_move, keys.m_side_move, awx, awy );
			if ( const float d = awx * wall_n.m_x + awy * wall_n.m_y; d < 0.f )
				awx -= d * wall_n.m_x, awy -= d * wall_n.m_y;
			const float ayr      = deg2rad( keys.m_view_point.m_y );
			along.m_forward_move = awx * std::cosf( ayr ) + awy * std::sinf( ayr );
			along.m_side_move    = awx * std::sinf( ayr ) - awy * std::cosf( ayr );
			bool along_ok        = false;
			restore( );
			for ( int k = 0; k < k_hold_ticks && awx * awx + awy * awy > 1.f; ++k ) {
				sim_out_t q{ };
				if ( !chain( along, q ) || ( !( q.m_flags & fl_onground ) && pinned( q.m_vel ) ) )
					break;
				if ( q.m_flags & fl_onground ) {
					along_ok = q.m_origin.m_z > m_ground_z + k_land_above;
					break;
				}
			}
			s_count[ wc_hold_along ] += along_ok;
			restore( );
			const c_user_cmd hold = along_ok ? along : with( wall_yaw, 0.f, hduck );
			if ( along_ok || hold_lands( hold ) ) {
				// lab P67: a land now beats one more hang tick ( hang -14%, catches same )
				const float F  = k_hull_step / ( ipt * airaccel * ipt * friction );
				const bool hd  = ( hold.m_buttons & in_duck ) != 0;
				const auto& fine = fine_rungs( );
				for ( size_t i = 1; i < fine.size( ) && !held; ++i ) {
					const c_user_cmd c = with( wall_yaw, fine[ i ] * F / ( hd ? 0.34f : 1.f ), hd );
					sim_out_t o{ };
					if ( !sim( c, o ) )
						break;
					if ( ( o.m_flags & fl_onground ) && o.m_origin.m_z > m_ground_z + k_land_above ) {
						send( c );
						landed = held = true;
						catch_kind = 1;
						++s_count[ wc_hold_land ];
						branch = "hold_land";
					}
				}
				if ( !held ) {
					send( hold );
					held = m_holding = true;
					m_hold_buttons    = hold.m_buttons;
					++s_count[ wc_hold ];
					branch = "hold";
				}
			}
		}
		if ( !held && start_pinned ) {
			exit_pin( );
			branch = "exit";
		} else if ( !held && !far_pin ) {
			const float F  = k_hull_step / ( ipt * airaccel * ipt * friction );
			// crouch catches off = no crouch pops in demos: other stance never sent ( lab P61 vs P57: rows -30% )
			bool live[ 2 ] = { true, GET_VARIABLE( g_variables.m_wall_climb_duck, bool ) };
			float best_d   = FLT_MAX, best_xy = 0.f;
			c_user_cmd best_c{ };
			bool have_park = false, best_snag = false;
			int pin_tries  = 0;
			sim_out_t last{ };
			struct park_t {
				float d, xy;
				c_user_cmd c;
				bool snag;
			};
			std::vector< park_t > parks;
			// lab P69: a flush park sits 1e-4..3e-3 off the face, inside both DIST_EPSILONs, so a disp patch 0.0024 proud across a vertical
			// seam stops it dead ( keys rest 1/32 out and slide past ). moving along, a sim that keeps under k_snag_keep of it snagged
			const c_vector ft( wall_n.m_y, -wall_n.m_x, 0.f );
			const float along0 = start_vel.m_x * ft.m_x + start_vel.m_y * ft.m_y;
			const bool seam_on = std::fabsf( along0 ) > k_snag_along;
			const auto snags   = [ & ]( const c_vector& v ) {
				return seam_on && ( v.m_x * ft.m_x + v.m_y * ft.m_y ) * ( along0 < 0.f ? -1.f : 1.f ) < k_snag_keep * std::fabsf( along0 );
			};
			// park margin ( lab P94, brush walls ): an END inside the margin of the face is no park and no keys win: the server START can
			// sit in the face there ( 11-12 log pins ). your keys end 0.001 off a tilted face too, not 1/32
			const float face_dist   = wall_tr.m_plane.m_distance;
			const float park_margin = std::clamp( GET_VARIABLE( g_variables.m_wall_climb_park_margin, float ), 0.f, k_park_margin_max );
			const bool margin_on    = !disp_wall && park_margin > 0.f;
			const auto flush        = [ & ]( const sim_out_t& o ) {
				return margin_on && face_gap( o.m_origin, wall_n, face_dist, ( o.m_flags & fl_ducking ) != 0 ) < park_margin;
			};
			// 1 caught, 0 go on, -1 out of clock
			const auto test = [ & ]( const c_user_cmd& c, const bool flip, const bool park ) {
				if ( !sim( c, last ) )
					return -1;
				if ( last.m_flags & fl_onground ) {
					// fall hop: only an unduck flip stays your keys ( feet 9 lower = the floor you reach anyway, ticks early ); a duck flip or your own
					// stance lands only where your keys do not = a lip
					if ( ( m_jump_hop || ( flip && user_duck ) ) && last.m_origin.m_z < m_ground_z - k_low_ledge ) {
						++s_count[ wc_low ];
						branch = "low";
						return 1;
					}
					sim_out_t own{ };
					if ( sim( keys, own ) && ( own.m_flags & fl_onground ) ) {
						++s_count[ wc_own ];
						branch = "own";
						return 1;
					}
					send( c );
					landed     = true;
					catch_kind = flip ? 2 : 1;
					++s_count[ wc_land ];
					s_count[ wc_fall_land ] += last.m_origin.m_z < m_ground_z - k_low_ledge;
					s_count[ wc_flip ] += flip;
					branch = flip ? "land_flip" : "land";
					botox_dbg_log( "WC LAND: duck=%d fwd=%.5f side=%.5f z=%.3f vz=%.2f n=%.3f,%.3f,%.3f disp=%d", ( c.m_buttons & in_duck ) != 0, c.m_forward_move,
					               c.m_side_move, origin.m_z, start_vel.m_z, wall_n.m_x, wall_n.m_y, wall_n.m_z, disp_wall ? 1 : 0 );
					return 1;
				}
				if ( pinned( last.m_vel ) ) {
					if ( pin_tries < k_pin_tries && !you_leave && pin_catch_on ) {
						++pin_tries;
						const bool cd = ( c.m_buttons & in_duck ) != 0;
						bool hd = cd, lands = hold_lands( with( wall_yaw, 0.f, cd ) );
						// lab P71: a zero hold in the other stance that lands counts too ( first +1.3%, rows +1% ), the hold follows in it
						if ( !lands && GET_VARIABLE( g_variables.m_wall_climb_duck, bool ) && sim( c, last ) && pinned( last.m_vel ) ) {
							hd    = !cd;
							lands = hold_lands( with( wall_yaw, 0.f, hd ) );
							s_count[ wc_pin_flip ] += lands;
						}
						if ( lands ) {
							send( c );
							landed = held = m_holding = true;
							catch_kind                = 3;
							m_hold_buttons            = hd ? ( c.m_buttons | in_duck ) : ( c.m_buttons & ~in_duck );
							++s_count[ wc_pin_catch ];
							branch = "pin_catch";
							botox_dbg_log( "WC PIN CATCH: duck=%d hold duck=%d fwd=%.5f z=%.3f vz=%.2f n=%.3f,%.3f disp=%d", cd, hd, c.m_forward_move, origin.m_z,
							               start_vel.m_z, wall_n.m_x, wall_n.m_y, disp_wall ? 1 : 0 );
							return 1;
						}
					}
					return 0;
				}
				if ( park && !flip && !slowed( last.m_vel ) && !flush( last ) ) {
					const float d = face_d( last.m_origin, wall_n );
					parks.push_back( { d, last.m_vel.length_2d( ), c, snags( last.m_vel ) } );
					if ( d < best_d )
						best_d = d, best_c = c, best_xy = last.m_vel.length_2d( ), have_park = true;
				}
				return 0;
			};
			const auto scan_cut = [ & ]( ) {
				if ( !sims || !budget.cannot_fit( budget.used_us( ) * k_reserve_sims / sims ) )
					return false;
				++s_count[ wc_scan_cut ];
				return true;
			};
			const auto& fine = fine_rungs( );
			int r = 0;
			// flush rungs first ( brush walls ): the away read sim, the presses that end on the last floats before the face ( land probe,
			// never a park: parked there the server's face drift pins more, lab brushY 257 -> 283 ticks ), then the margin park in one press
			for ( int pass = 0; pass < 2 && fr_on && !r; ++pass ) {
				if ( !live[ pass ] )
					continue;
				if ( scan_cut( ) ) {
					r = -1;
					break;
				}
				const bool duck = pass ? !user_duck : user_duck;
				r               = test( with( wall_yaw, -fr_cal, duck ), pass != 0, false );
				const float k   = flush_k( last );
				if ( r || pinned( last.m_vel ) || !( k > 1e-3f ) )
					continue;
				const bool rising = k_rise_vz < last.m_vel.m_z;
				if ( pass && rising ) {
					live[ 1 ] = false; // no ground this tick, the ladder's own rise skip
					++s_count[ wc_rise ];
					continue;
				}
				for ( size_t j = 0; j < std::size( k_flush_ends ) && !rising && !r; ++j )
					if ( const float w = flush_wish( duck, k, 0.5 * fr_u * k_flush_ends[ j ] ); w != FLT_MAX ) {
						r = test( with( wall_yaw, w, duck ), pass != 0, false );
						s_count[ wc_flush ] += r > 0 && landed;
					}
				// flush dither ( k_flush_dither ): the half float press, END x a few floats over
				if ( const float w0 = flush_wish( duck, k, 0.5 * fr_u ); w0 != FLT_MAX )
					for ( int d = 0; d < k_flush_dither && !rising && !r; ++d ) {
						// a cut here leaves the margin park its one sim ( the ladder's own cut check ends the scan )
						if ( scan_cut( ) )
							break;
						// a wish with your along speed has addspeed <= 0 = no accel, rung 0 again: every try leans against it, at rest both sides
						const float a = seam_on ? ( along0 < 0.f ? 1.f : -1.f ) * k_flush_dstep * static_cast< float >( d + 1 )
						                        : ( d & 1 ? -1.f : 1.f ) * k_flush_dstep * static_cast< float >( d / 2 + 1 );
						r             = test( with( wall_yaw + rad2deg( std::atan2f( a, w0 ) ), std::sqrtf( w0 * w0 + a * a ), duck ), pass != 0, false );
						s_count[ wc_dither ] += r > 0 && landed;
					}
				if ( !r && margin_on && !pass )
					if ( const float w = flush_wish( duck, k, static_cast< double >( park_margin ) + fr_u ); w != FLT_MAX )
						r = test( with( wall_yaw, w, duck ), false, true );
			}
			for ( size_t i = 0; i < fine.size( ) && !r; ++i )
				for ( int pass = 0; pass < 2 && !r; ++pass ) {
					if ( !live[ pass ] )
						continue;
					if ( scan_cut( ) ) {
						r = -1;
						break;
					}
					const bool duck = pass ? !user_duck : user_duck;
					r               = test( with( wall_yaw, fine[ i ] * F / ( duck ? 0.34f : 1.f ), duck ), pass != 0, true );
					if ( !r && !i && pass && last.m_vel.m_z > k_rise_vz ) {
						live[ 1 ] = false; /* flip stance never grounds rising this fast; your stance still parks */
						++s_count[ wc_rise ];
					}
				}
			// park sits at contact, a lip lands 1-2 floats out ( 10-08 lab P54 ): away rungs land / pin catch only, never park. brush walls:
			// they park ( the margin de-flush: a START inside the margin has no into press that ends outside it )
			for ( size_t i = 1; i < fine.size( ) && !r; ++i ) {
				if ( fine[ i ] < k_away_lo )
					continue;
				if ( scan_cut( ) ) {
					r = -1;
					break;
				}
				r = test( with( wall_yaw, -fine[ i ] * F / ( user_duck ? 0.34f : 1.f ), user_duck ), false, margin_on );
				s_count[ wc_away ] += r > 0 && ( landed || held );
			}
			for ( const float m : k_coarse ) {
				if ( r || scan_cut( ) ) {
					r = r ? r : -1;
					break;
				}
				r = test( with( wall_yaw, m * F / ( user_duck ? 0.34f : 1.f ), user_duck ), false, true );
			}
			const float vel_yaw = rad2deg( std::atan2f( start_vel.m_y, start_vel.m_x ) );
			const float side    = std::remainderf( vel_yaw - wall_yaw, 360.f ) < 0.f ? 1.f : -1.f;
			for ( const float f : k_along_fwd )
				for ( const float a : k_along_off )
					for ( int pass = 0; pass < 2 && !r; ++pass ) {
						if ( !live[ pass ] )
							continue;
						if ( scan_cut( ) ) {
							r = -1;
							break;
						}
						r = test( with( wall_yaw + side * a, f, pass ? !user_duck : user_duck ), pass != 0, false );
						s_count[ wc_along ] += r > 0;
					}
			if ( r <= 0 ) {
				// a clock cut mid ladder must still compare your keys and exit a pin ( lab: 3 sims past the cap ), + the seam away rungs
				cut        = false;
				commit_end = sims + k_commit_sims + 3 * k_robust_parks + static_cast< int >( std::size( k_coarse ) );
				// 10-31 09:57 log: 21 parks the server pinned that wc simmed free ( 14 rising = jump killed ). START drifts z 1 ulp + 1e-3 u/s a
				// tick ( lab FL_NOISE 1 ): the park must stay free from START nudged into the face, lab P62 pinned ticks -53%, catches same.
				// parks that keep their along speed go first ( seam )
				if ( have_park ) {
					std::sort( parks.begin( ), parks.end( ), [ ]( const park_t& a, const park_t& b ) { return a.snag != b.snag ? b.snag : a.d < b.d; } );
					have_park = false;
					for ( int p = 0; p < static_cast< int >( parks.size( ) ) && p < k_robust_parks && !have_park; ++p ) {
						// 11-03 online log: START never drifts into the face ( 41 / 42 WC DIV ), the 1 / 2 ulp nudges pinned every flush park =
						// park, keys_rob, park ( 194 / 430 ticks your keys ). into face vel only: lab online wallA first +13%, rows +13%, stuck 0
						c_vector vel = start_vel;
						vel.m_x -= wall_n.m_x * k_robust_vel;
						vel.m_y -= wall_n.m_y * k_robust_vel;
						restore( );
						set_vel( vel );
						sim_out_t q{ };
						const bool ok = chain( parks[ p ].c, q ) && !pinned( q.m_vel );
						if ( ok )
							best_d = parks[ p ].d, best_c = parks[ p ].c, best_xy = parks[ p ].xy, best_snag = parks[ p ].snag, have_park = true;
					}
					s_count[ wc_robust ] += !have_park;
					s_count[ wc_seam_park ] += have_park && !best_snag && std::any_of( parks.begin( ), parks.end( ), [ & ]( const park_t& p ) { return p.snag && p.d < best_d; } );
				}
				sim_out_t k{ };
				const bool kok = sim( keys, k );
				const bool kpin = kok && !( k.m_flags & fl_onground ) && pinned( k.m_vel );
				const bool ksnag = kok && !kpin && !( k.m_flags & fl_onground ) && snags( k.m_vel );
					// 11-17: auto align's pj creep / contact seek press is exempt ( no wc = it goes out anyway ): vetoed, a cut ladder parks at the
					// same START gap every tick and auto align asks the same press again = never flush. a later feature's rewrite is not exempt
					const bool aa_press = aa_sent_cmd == cmd->m_command_number && keys.m_forward_move == aa_sent_fwd && keys.m_side_move == aa_sent_side;
					const bool kflush = kok && !kpin && !( k.m_flags & fl_onground ) && flush( k ) && !aa_press;
					s_count[ wc_margin ] += kflush && have_park;
				// lab P69: every park snags ( or none is robust ) and your keys snag too = away rungs, one step out of DIST_EPSILON for the
				// crossing tick ( 0.2 F = 1/160u clears a 0.0024 seam ). wallA seam snags 128 -> 27, first + rows +1%
				bool seam_away = false;
				if ( ksnag && !you_leave && ( !have_park || best_snag ) )
					for ( const float m : k_coarse ) {
						const c_user_cmd c = with( wall_yaw, -m * F / ( user_duck ? 0.34f : 1.f ), user_duck );
						sim_out_t o{ };
						if ( !sim( c, o ) )
							break;
						if ( !( o.m_flags & fl_onground ) && !pinned( o.m_vel ) && !snags( o.m_vel ) ) {
							best_d = face_d( o.m_origin, wall_n ), best_c = c, best_xy = o.m_vel.length_2d( ), best_snag = false;
							have_park = seam_away = true;
							++s_count[ wc_seam ];
							break;
						}
					}
				s_count[ wc_aa_leave ] += !you_leave && wish_leaves_wall( keys, wall_n );
				// 11-17 log ( nuke skin lip -189.97 ): your keys land ( auto align's flush, a pixel jump ) where no rung did ( ladder clock cut
				// to 2 sims ): a park here turned that landing into a miss. lab FL_KLAND neutral on the grid
				const bool kland = kok && ( k.m_flags & fl_onground );
				if ( kland ) {
					++s_count[ wc_own ];
					branch = "keys_land";
				} else if ( you_leave ) {
					++s_count[ wc_leave ];
					branch = "leave";
					if ( kpin )
						exit_pin( );
				} else if ( have_park ) {
					if ( kok && !kpin && !kflush && !( k.m_flags & fl_onground ) && face_d( k.m_origin, wall_n ) <= best_d + k_keys_ulp && !( ksnag && !best_snag ) ) {
						++s_count[ wc_keys ];
						branch = "keys";
					} else if ( kok && !kpin && !kflush && !( k.m_flags & fl_onground ) && best_xy < k.m_vel.length_2d( ) - k_park_keep &&
					            ( !wish_leaves_wall( keys, wall_n ) || best_xy < k_glue_xy ) ) {
						// park sends ~0 wish: froze w+strafe gain ( 10-08 log u 37 s 32 x10 ) and sat in corners at xy 0. not auto align's push off
						// ( 10-08 20:40 log: 18 / 40 sent it, wall lost 2-3 ticks ), unless the park is dead on the face: 11-05 14:56 log a pin under
						// an overhang zeroed 242 u/s, then park held you there 0.2 u/s for the whole fall vs keys 8.4 ( 175 ticks, 0 catches after )
						const bool glue = wish_leaves_wall( keys, wall_n );
						++s_count[ glue ? wc_unglue : wc_park_keep ];
						branch = glue ? "keys_glue" : "keys_pk";
					} else {
						send( best_c );
						++s_count[ wc_park ];
						branch = seam_away ? "seam" : "park";
					}
					free_sent = true;
				} else if ( kpin ) {
					exit_pin( );
					branch = "exit";
				} else if ( !parks.empty( ) )
					branch = "keys_rob";
			}
		}
	} else if ( on_ground ) {
		m_holding = false;
		branch    = "ground";
		sim_out_t out{ };
		const bool spotted = !( cmd->m_buttons & in_jump ) && spot( );
		if ( !spotted && sim( *cmd, out ) ) {
			if ( pinned( out.m_vel ) || slowed( out.m_vel ) )
				exit_pin( );
			else if ( cmd->m_buttons & in_jump ) {
				trace_t tr{ };
				const c_vector from = origin + wall_n * k_seam_off;
				ray_t ray( from, from - c_vector( 0.f, 0.f, k_seam_below ), c_vector( -16.f, -16.f, 0.f ), c_vector( 16.f, 16.f, 72.f ) );
				g_interfaces.m_engine_trace->trace_ray( ray, mask_playersolid, &filter, &tr );
				if ( tr.m_fraction >= 1.f || from.m_z - tr.m_end.m_z > k_seam_floor ) {
					const float impulse = sv_jump_impulse ? sv_jump_impulse->get_float( ) : 301.993377f;
					const float gravity = sv_gravity ? sv_gravity->get_float( ) : 800.f;
					const float target  = k_jump_share * ( impulse * std::clamp( 1.f - stamina / 100.f, 0.f, 1.f ) - gravity * ipt );
					if ( out.m_vel.m_z < target ) {
						bool reached = false;
						for ( int i = 0; i <= k_back_steps && !reached; ++i ) {
							const c_user_cmd c = with( wall_yaw, -( static_cast< float >( i ) / static_cast< float >( k_back_steps ) ), user_duck );
							sim_out_t back{ };
							if ( !sim( c, back ) )
								break;
							if ( !( back.m_vel.m_z < target ) ) {
								cmd->m_forward_move = c.m_forward_move;
								cmd->m_side_move    = c.m_side_move;
								reached = jump_fix = true;
								++s_count[ wc_jump_back ];
								branch = "jump_back";
							}
						}
						if ( !reached && !cut ) {
							cmd->m_buttons &= ~in_jump;
							jump_fix = true;
							++s_count[ wc_jump_strip ];
							branch = "jump_strip";
							botox_dbg_log( "WC JUMP STRIP: vz=%.2f target=%.2f stam=%.1f z=%.3f", out.m_vel.m_z, target, stamina, origin.m_z );
						}
					}
				}
			}
		}
		// steer job off the jump tick: the ground tick has the clock spare, the job starts on the predicted first air START and gets one more
		// slice before the steer ( lab FL_SJUMP 150 )
		sim_out_t air{ };
		if ( ( cmd->m_buttons & in_jump ) && GET_VARIABLE( g_variables.m_wall_climb_seam_steer, bool ) && !you_leave &&
		     g_prediction.snapshot_slots( ) > k_spot_slot_roll && sim( *cmd, air ) && !( air.m_flags & fl_onground ) && air.m_vel.m_z > k_rise_vz &&
		     !pinned( air.m_vel ) && g_prediction.snapshot_save( k_spot_slot_base ) ) {
			m_spot.valid = false; /* its base slot is the job's now */
			steer_init( cmd->m_command_number + 1, air.m_vel );
			m_steer.pre = true, m_steer.pre_org = air.m_origin, m_steer.pre_vel = air.m_vel;
			steer_job( );
		}
	}

	// visualize: tick 1 = what goes out ( air stuck's cmd when it keeps the steering ), then wc's hold on a catch ( what every catch is
	// proven with ), else that cmd again. extra sims only with the option on, off the clock
	const long long us = budget.used_us( );
	if ( GET_VARIABLE( g_variables.m_wall_climb_visualize, bool ) ) {
		m_viz        = { };
		m_viz.valid  = true;
		m_viz.ground = on_ground;
		m_viz.branch = branch;
		m_viz.n      = wall_n;
		m_viz.sims   = sims;
		m_viz.half   = maxs.m_x;
		m_viz.height = maxs.m_z - mins.m_z;
		const c_vector mid = wall_tr.m_end + c_vector( 0.f, 0.f, ( mins.m_z + maxs.m_z ) * 0.5f );
		const float off    = face_d( mid, wall_n ) - wall_tr.m_plane.m_distance;
		m_viz.wall = std::fabsf( off ) <= 32.f ? mid - wall_n * off : mid - wall_n * ( maxs.m_x * ( std::fabsf( wall_n.m_x ) + std::fabsf( wall_n.m_y ) ) );
		if ( frozen ) /* in solid every trace starts solid: no face, label on you */
			m_viz.n = c_vector( ), m_viz.wall = origin + c_vector( 0.f, 0.f, ( mins.m_z + maxs.m_z ) * 0.5f );
		if ( !on_ground ) {
			const bool catching  = landed || held;
			const c_user_cmd out = as_steers && !catching && !jump_fix ? as_cmd : *cmd;
			const c_user_cmd next = catching ? with( wall_yaw, 0.f, ( out.m_buttons & in_duck ) != 0 ) : out;
			restore( );
			m_viz.path[ m_viz.path_n++ ] = origin;
			for ( int k = 0; k < k_viz_ticks; ++k ) {
				step( k ? next : out );
				sim_out_t o{ };
				read_out( o );
				m_viz.path[ m_viz.path_n++ ] = o.m_origin;
				if ( o.m_flags & fl_onground ) {
					m_viz.lands = o.m_origin.m_z > m_ground_z + k_land_above || ( !m_jump_hop && catching );
					m_viz.land  = o.m_origin;
					break;
				}
			}
		}
	}

	// wc t: every wall tick. u = end of your cmd, s = end of what wall climb sent ( s.xy < u.xy = it cost speed ). org / vel / yaw
	// = START + your keys, enough to replay the tick in fl_lab ( full floats: 11-05 %.4f hid 1e-5 lip windows, FL_RSENT replays what was sent ).
	// extra sims, debug log only, not in us=
	if ( GET_VARIABLE( g_variables.m_debug_log, bool ) ) {
		const auto raw = [ & ]( c_user_cmd c, sim_out_t& out ) {
			restore( );
			step( c );
			read_out( out );
		};
		sim_out_t u{ }, s{ };
		raw( keys, u );
		if ( cmd->m_forward_move != keys.m_forward_move || cmd->m_side_move != keys.m_side_move || cmd->m_buttons != keys.m_buttons )
			raw( *cmd, s );
		else
			s = u;
		botox_dbg_log( "WC T: %s g=%d n=%.2f,%.2f disp=%d gp=%.5f xy=%.1f u=%.1f/%.1f/%d s=%.1f/%.1f/%d fs=%.9g,%.9g->%.9g,%.9g j=%d/%d d=%d/%d sims=%d%s org=%.9g,%.9g,%.9g vel=%.9g,%.9g,%.9g yaw=%.9g gz=%.3f fd=%d jh=%d",
		               branch, on_ground, wall_n.m_x, wall_n.m_y, disp_wall ? 1 : 0, face_gap( origin, wall_n, wall_tr.m_plane.m_distance, user_duck ),
		               start_vel.length_2d( ), u.m_vel.length_2d( ), u.m_vel.m_z,
		               ( u.m_flags & fl_onground ) != 0, s.m_vel.length_2d( ), s.m_vel.m_z, ( s.m_flags & fl_onground ) != 0, keys.m_forward_move, keys.m_side_move,
		               cmd->m_forward_move, cmd->m_side_move, ( keys.m_buttons & in_jump ) != 0, ( cmd->m_buttons & in_jump ) != 0, user_duck,
		               ( cmd->m_buttons & in_duck ) != 0, sims, was_cut ? " CUT" : "", origin.m_x, origin.m_y, origin.m_z, start_vel.m_x, start_vel.m_y,
		               start_vel.m_z, keys.m_view_point.m_y, m_ground_z, start_ducking, m_jump_hop );
		if ( !as_steers ) {
			m_pred_cmd     = cmd->m_command_number;
			m_pred_org     = s.m_origin;
			m_pred_vel     = s.m_vel;
			m_pred_stomped = false;
		}
	}
	g_prediction.restore_entity_to_predicted_frame( frame );
	s_count[ wc_sims ] += sims;
	++s_count[ wc_ticks ];
	s_us += us;
	s_us_worst = std::max( s_us_worst, us );
	if ( was_cut )
		++s_count[ wc_cut ];
	const bool caught_now = landed || held || jump_fix;
	// a frozen hull goes nowhere on air stuck's cmd either: the unfreeze takes it like a catch
	if ( as_steers ) {
		if ( caught_now || freed ) {
			g_air_stuck_owns_cmd = g_air_stuck_authored_view_valid = g_air_stuck_stamp_valid = false;
			++s_count[ wc_as_take ];
		} else
			*cmd = as_cmd;
	}
	m_hit          = landed;
	m_free_cmd     = free_sent && ( !as_steers || caught_now || freed ) ? cmd->m_command_number : -1;
	m_sent_fwd     = cmd->m_forward_move;
	m_sent_side    = cmd->m_side_move;
	m_sent_buttons = cmd->m_buttons;
	m_sent_yaw     = cmd->m_view_point.m_y;
	// wig: START along speed flipped since the last wall tick ( both > 2 u/s ) = what that tick sent, or a later feature that rewrote it
	if ( !on_ground ) {
		const float along = start_vel.m_x * wall_n.m_y - start_vel.m_y * wall_n.m_x;
		if ( m_wig_cmd == cmd->m_command_number - 1 && m_wig_n.m_x * wall_n.m_x + m_wig_n.m_y * wall_n.m_y > 0.9f && std::fabsf( along ) > 2.f &&
		     std::fabsf( m_wig_along ) > 2.f && ( along > 0.f ) != ( m_wig_along > 0.f ) ) {
			++s_count[ wc_wig ];
			static int s_wig_logged = 0;
			if ( s_wig_logged < 128 && ++s_wig_logged )
				botox_dbg_log( "WC WIG: along %.2f->%.2f by=%s%s now=%s z=%.3f vz=%.2f keys=%.1f,%.1f n=%.2f,%.2f disp=%d", m_wig_along, along, m_wig_branch,
				               m_stomp_cmd == m_wig_cmd ? " STOMPED" : "", branch, origin.m_z, start_vel.m_z, g_movement.m_user_forward_move_raw,
				               g_movement.m_user_side_move_raw, wall_n.m_x, wall_n.m_y, disp_wall ? 1 : 0 );
		}
		m_wig_cmd = cmd->m_command_number, m_wig_along = along, m_wig_n = wall_n, m_wig_branch = branch;
	}
	if ( caught_now )
		m_catch_cmd = cmd->m_command_number;
	if ( catch_kind ) {
		m_ck_cmd = cmd->m_command_number, m_ck_kind = catch_kind, m_ck_buttons = cmd->m_buttons;
		m_ck_org = origin, m_ck_vel = start_vel;
		m_ck_fwd = cmd->m_forward_move, m_ck_side = cmd->m_side_move, m_ck_yaw = cmd->m_view_point.m_y;
	}
	if ( landed || jump_fix )
		m_act_tick = g_interfaces.m_global_vars_base->m_tick_count;
}

// face wc reads, where the sent cmd takes you ( green end = a land over your jump floor ), on ground the spot scan along the wall
void n_wall_climb::impl_t::render( )
{
	if ( !m_viz.valid || !GET_VARIABLE( g_variables.m_wall_climb_visualize, bool ) || !GET_VARIABLE( g_variables.m_wall_climb, bool ) ||
	     !g_input.check_input( &GET_VARIABLE( g_variables.m_wall_climb_key, key_bind_t ) ) || !g_ctx.m_local || !g_ctx.m_local->is_alive( ) ||
	     !g_interfaces.m_engine_client->is_in_game( ) )
		return;

	const c_color& col       = GET_VARIABLE( g_variables.m_wall_climb_visualize_color, c_color );
	const unsigned int color = col.get_u32( );
	const unsigned int green = c_color( 90, 255, 120, 255 ).get_u32( );
	const unsigned int red   = c_color( 255, 80, 80, 255 ).get_u32( );
	const unsigned int grey  = c_color( 160, 160, 160, 170 ).get_u32( );

	const auto line = [ & ]( const c_vector& a, const c_vector& b, const unsigned int c, const float w ) {
		c_vector_2d sa, sb;
		if ( g_render.world_to_screen( a, sa ) && g_render.world_to_screen( b, sb ) )
			g_render.m_draw_data.emplace_back( e_draw_type::draw_type_line, std::make_any< line_draw_object_t >( line_draw_object_t{ sa, sb, c, w } ) );
	};
	const auto dot = [ & ]( const c_vector& p, const float r, const unsigned int c ) {
		c_vector_2d s;
		if ( g_render.world_to_screen( p, s ) )
			g_render.m_draw_data.emplace_back( e_draw_type::draw_type_filled_circle,
			                                   std::make_any< filled_circle_draw_object_t >( filled_circle_draw_object_t( s, r, c, 12 ) ) );
	};
	const auto label = [ & ]( const c_vector& p, const std::string& str, const unsigned int c ) {
		auto* font = g_render.m_fonts[ e_font_names::font_name_verdana_11 ];
		c_vector_2d s;
		if ( !font || !g_render.world_to_screen( p, s ) )
			return;
		text_draw_object_t text;
		text.m_font       = font;
		text.m_position   = c_vector_2d( s.m_x - font->CalcTextSizeA( font->FontSize, FLT_MAX, 0.f, str.c_str( ) ).x * 0.5f, s.m_y - font->FontSize );
		text.m_text       = str;
		text.m_color      = c;
		text.m_draw_flags = text_flag_dropshadow;
		g_render.m_draw_data.emplace_back( e_draw_type::draw_type_text, std::make_any< text_draw_object_t >( text ) );
	};

	const c_vector& n = m_viz.n;
	const float nl    = std::sqrtf( n.m_x * n.m_x + n.m_y * n.m_y );
	const c_vector t  = nl > 1e-3f ? c_vector( n.m_y / nl, -n.m_x / nl, 0.f ) : c_vector( 1.f, 0.f, 0.f );
	const c_vector up( 0.f, 0.f, m_viz.height * 0.5f );
	const c_vector side = t * m_viz.half;
	const c_vector face[ 4 ] = { m_viz.wall - side - up, m_viz.wall + side - up, m_viz.wall + side + up, m_viz.wall - side + up };

	poly_draw_object_t poly{ };
	poly.m_color   = col.get_u32( 0.18f );
	bool on_screen = nl > 1e-3f;
	for ( int i = 0; i < 4 && on_screen; i++ )
		on_screen = g_render.world_to_screen( face[ i ], poly.m_points[ i ] );
	if ( on_screen ) {
		poly.m_count = 4;
		g_render.m_draw_data.emplace_back( e_draw_type::draw_type_poly, std::make_any< poly_draw_object_t >( poly ) );
	}
	for ( int i = 0; i < 4 && nl > 1e-3f; i++ )
		line( face[ i ], face[ ( i + 1 ) % 4 ], color, 1.f );
	line( m_viz.wall, m_viz.wall + n * 8.f, color, 1.f );
	label( m_viz.wall + up + c_vector( 0.f, 0.f, 4.f ), std::format( "wc {} {}", m_viz.branch, m_viz.sims ), color );

	if ( !m_viz.ground ) {
		for ( int i = 0; i + 1 < m_viz.path_n; i++ )
			line( m_viz.path[ i ], m_viz.path[ i + 1 ], color, 1.5f );
		if ( m_viz.path_n > 1 )
			dot( m_viz.path[ m_viz.path_n - 1 ], m_viz.lands ? 5.f : 3.f, m_viz.lands ? green : color );
		if ( m_viz.lands )
			label( m_viz.land + c_vector( 0.f, 0.f, 8.f ), std::format( "{:+.0f}", m_viz.land.m_z - m_ground_z ), green );
		return;
	}

	// spot scan: green = climbed off that spot, red = nothing / sticky, grey = blocked or not run yet, big = where you get walked
	const auto& j = m_spot;
	if ( !j.valid )
		return;
	const c_vector st( j.n.m_y, -j.n.m_x, 0.f );
	const auto at_idx = [ ]( const int i ) { return ( i & 1 ? 1.f : -1.f ) * k_spot_step * static_cast< float >( ( i + 1 ) / 2 ); };
	int best = -1;
	for ( int i = 0; i < j.idx; ++i )
		if ( j.score[ i ] > 0 && ( best < 0 || j.score[ i ] > j.score[ best ] ) )
			best = i;
	for ( int i = 0; i < j.count; ++i ) {
		const c_vector p    = j.base + st * at_idx( i ) + c_vector( 0.f, 0.f, 1.f );
		const int s         = i < j.idx ? j.score[ i ] : -2;
		const unsigned int c = s > 0 ? green : s == 0 ? red : grey;
		dot( p, i == best ? 5.f : 2.5f, c );
	}
	if ( best >= 0 ) {
		const c_vector p = j.base + st * at_idx( best ) + c_vector( 0.f, 0.f, 1.f );
		line( g_ctx.m_local->get_abs_origin( ) + c_vector( 0.f, 0.f, 1.f ), p, green, 1.5f );
		label( p + c_vector( 0.f, 0.f, 10.f ), std::format( "+{:.0f}", static_cast< float >( j.score[ best ] - 1000 ) ), green );
	}
}
