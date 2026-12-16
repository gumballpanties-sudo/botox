#include "movement_internal.h"
#include "texturebug_common.h"
#include "texturebug_wallstrafe.h"
#include "surf_corner.h"
#include "edgebug.h"
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>

extern void botox_dbg_log( const char* fmt, ... );
extern bool botox_is_ladder_trace( const trace_t& tr );
extern bool g_air_stuck_owns_cmd;

bool g_les_surf_owns   = false;
bool g_les_surf_pinned = false;
int g_ls_fired         = 0;
int g_les_surf_pin_cmd = -1;

namespace
{
	constexpr float k_surf_nz_min = 0.20f;
	constexpr float k_surf_nz_max = 0.70f;
	constexpr float k_wish_max    = 450.f;
	constexpr float k_duck_crop   = 0.34f;
	constexpr float k_dist_eps    = 0.03125f;
	constexpr float k_rad         = 57.2957795f;
	constexpr float k_min_frac    = 1.05e-4f;
	constexpr float k_soft_sink   = 12.f;

	int s_ls_state = 0; /* 0 idle, 1 catch, 2 ride, 3 pin */
	int s_user_duck = -1; /* auto crouch off: your duck key goes into every sim and the sent cmd, -1 = ours */

	/* Console feedback (only while the visualize option is on). good=true prints in green. */
	void ls_con( const bool good, const char* fmt, ... )
	{
		if ( !g_interfaces.m_convar || !GET_VARIABLE( g_variables.m_les_surf_visualize, bool ) )
			return;

		char buf[ 256 ]{ };
		va_list args;
		va_start( args, fmt );
		std::vsnprintf( buf, sizeof( buf ) - 2, fmt, args );
		va_end( args );
		std::strcat( buf, "\n" );

		g_interfaces.m_convar->console_color_printf( good ? c_unsigned_char_color( 90, 255, 130, 255 ) : c_unsigned_char_color( 255, 120, 90, 255 ),
		                                             "[edge glide] " );
		g_interfaces.m_convar->console_color_printf( c_unsigned_char_color( 230, 230, 230, 255 ), "%s", buf );
	}

	int s_ride_ticks = 0;  /* ticks in a row it owned, for the end line of the log */
	float s_ride_left = 0.f; /* slope left ahead of the hull on the last of them */

	void ls_lost( const char* reason, const float z, const float vz )
	{
		if ( s_ride_ticks > 0 )
			botox_dbg_log( "LSURF: end %s ticks=%d left=%.1f z=%.1f vz=%.1f: %s", s_ls_state == 3 ? "pin" : s_ls_state == 1 ? "catch" : "ride", s_ride_ticks, s_ride_left, z,
			               vz, reason );
		s_ride_ticks = 0;
		if ( s_ls_state > 0 )
			ls_con( false, "lost (was %s): %s | z=%.1f vz=%.1f",
			        s_ls_state == 3 ? "pin" : ( s_ls_state == 1 ? "catch" : "ride" ), reason, z, vz );
		s_ls_state = 0;
	}

	bool ls_moves_ent( c_base_entity* const e )
	{
		if ( !e || e->get_index( ) == 0 )
			return true;
		const int g = e->get_collision_group( );
		return g != e_collision_group::collision_group_debris && g != e_collision_group::collision_group_debris_trigger &&
		       g != e_collision_group::collision_group_interactive_debris && g != e_collision_group::collision_group_pushaway &&
		       g != e_collision_group::collision_group_weapon;
	}

	struct ls_filter_t : n_tb::c_trace_filter_tb_world_props {
		using c_trace_filter_tb_world_props::c_trace_filter_tb_world_props;
		bool should_hit_entity( c_base_entity* entity, int mask ) override
		{
			if ( !c_trace_filter_tb_world_props::should_hit_entity( entity, mask ) )
				return false;
			if ( ( entity->get_ref_ehandle( ) >> 16 ) == ( 1u << 15 ) )
				return true;
			return ls_moves_ent( entity );
		}
	};

	struct surf_surface_t {
		bool found        = false;
		bool touching     = false;
		bool has_flat_top = false;
		c_vector n        = { }; // full 3D slope normal (0 < n.z < 0.7)
		c_vector n_xy     = { }; // unit horizontal outward normal
		c_vector lip_pos  = { }; // highest surfable ridge / bevel-to-flat lip point
		float top_z       = 0.f;
		float lip_d       = 0.f; // lip_pos_xy dot n_xy
		int hit_tick      = 0;
		float entry       = 0.f; // > 0: the fall passes the lip height short of the slope's near end and comes in over that end this many seconds from now
	};

	struct {
		int cmd     = -1;
		int buttons = 0;
		float yaw   = 0.f;
		float fwd   = 0.f;
		float side  = 0.f;
	} s_ls_sent;

	struct {
		int cmd    = -1;
		float yaw  = 0.f;
		float wish = 0.f;
		bool duck  = false;
	} s_next_pin;

	struct {
		float time       = -1.f;
		bool active      = false;
		bool pinned      = false;
		bool catch_mode  = false;
		c_vector pos     = { };
		c_vector n_xy    = { };
		c_vector tangent = { };
		float crest_z    = 0.f;
		float nz         = 0.f;
		float end_vz     = 0.f;
	} s_viz;

	surf_surface_t s_mem_lip{ };
	c_vector s_last_tangent = { };
	float s_last_tang_time  = -1.f;

	void clear_pin_plan( )
	{
		s_next_pin.cmd = -1;
	}

	bool is_surf_normal( const c_vector& n )
	{
		return n.m_z > k_surf_nz_min && n.m_z < k_surf_nz_max;
	}

	c_vector horiz_unit( const c_vector& v )
	{
		const float l = std::sqrtf( v.m_x * v.m_x + v.m_y * v.m_y );
		return l > 1e-5f ? c_vector( v.m_x / l, v.m_y / l, 0.f ) : c_vector( 0.f, 0.f, 0.f );
	}

	float ls_max_speed( c_base_entity* local )
	{
		float speed = std::max( local->get_max_speed( ), 0.f );
		if ( auto* const weapon = g_interfaces.m_client_entity_list->get< c_base_entity >( local->get_active_weapon_handle( ) );
		     weapon && g_interfaces.m_weapon_system ) {
			if ( const c_weapon_data* const data = g_interfaces.m_weapon_system->get_weapon_data( weapon->get_item_definition_index( ) ) ) {
				if ( const float w = data->m_max_speed[ local->is_scoped( ) ? 1 : 0 ]; w > 1.f )
					speed = std::min( speed, w );
			}
		}
		if ( const float st = local->get_stamina( ); st > 0.f ) {
			const float s = std::clamp( 1.f - st / 100.f, 0.f, 1.f );
			speed *= s * s;
		}
		return speed > 1.f ? speed : std::max( g_prediction.m_real_max_speed, 250.f );
	}

	float lip_gap( const surf_surface_t& sf, const c_vector& o, const c_vector& mins, const c_vector& maxs )
	{
		return ( o.m_x * sf.n_xy.m_x + o.m_y * sf.n_xy.m_y - sf.lip_d ) +
		       std::min( sf.n_xy.m_x * mins.m_x, sf.n_xy.m_x * maxs.m_x ) +
		       std::min( sf.n_xy.m_y * mins.m_y, sf.n_xy.m_y * maxs.m_y );
	}

	float closing_vel( const surf_surface_t& sf, const c_vector& v )
	{
		return -( v.m_x * sf.n_xy.m_x + v.m_y * sf.n_xy.m_y );
	}

	void set_world_move( c_user_cmd* cmd, const float world_yaw, const float wish, const bool want_duck )
	{
		const bool duck = s_user_duck < 0 ? want_duck : s_user_duck != 0;
		cmd->m_buttons =
		    ( cmd->m_buttons & ~( in_forward | in_back | in_moveleft | in_moveright | in_duck | in_speed ) ) | ( duck ? in_duck : 0 );
		if ( wish <= 0.f ) {
			cmd->m_forward_move = 0.f;
			cmd->m_side_move    = 0.f;
			return;
		}
		const float w       = std::min( wish, k_wish_max );
		const float r       = deg2rad( world_yaw - cmd->m_view_point.m_y );
		cmd->m_forward_move = std::cosf( r ) * w;
		cmd->m_side_move    = -std::sinf( r ) * w;
	}

	void press_closing( const surf_surface_t& sf, const float c0, const float c_target, const bool duck, const float k_acc,
	                    float& out_yaw, float& out_wish )
	{
		const float into_yaw = rad2deg( std::atan2f( -sf.n_xy.m_y, -sf.n_xy.m_x ) );
		if ( c_target == 0.f && std::fabsf( c0 ) < 1e-6f ) {
			out_yaw  = into_yaw;
			out_wish = 0.f;
			return;
		}
		float wv = c_target >= c0 ? std::max( ( c_target - c0 ) / k_acc, c_target ) : -std::max( ( c0 - c_target ) / k_acc, -c_target );
		wv += ( wv >= 0.f ) ? FLT_EPSILON : -FLT_EPSILON;
		out_wish = std::min( std::fabsf( wv ) / ( duck ? k_duck_crop : 1.f ), k_wish_max );
		out_yaw  = std::remainderf( into_yaw + ( wv >= 0.f ? 0.f : 180.f ), 360.f );
	}

	void turn_closing( const surf_surface_t& sf, const c_vector& v, const float dv, const bool duck, const float k_acc,
	                   float& out_yaw, float& out_wish )
	{
		const float vxy = std::max( v.length_2d( ), 1e-3f );
		float px = -v.m_y / vxy, py = v.m_x / vxy;
		float into = -( px * sf.n_xy.m_x + py * sf.n_xy.m_y );
		if ( ( into < 0.f ) != ( dv < 0.f ) ) {
			px   = -px;
			py   = -py;
			into = -into;
		}
		const float add = std::min( std::fabsf( dv ) / std::max( std::fabsf( into ), 1e-3f ), 30.f );
		out_wish        = std::min( std::max( add / k_acc, add ) / ( duck ? k_duck_crop : 1.f ), k_wish_max );
		out_yaw         = std::remainderf( rad2deg( std::atan2f( py, px ) ), 360.f );
	}

	bool make_wallstrafe_move( const surf_surface_t& sf, const c_vector& tangent, const c_vector& v, const float c_target,
	                           const bool duck, const float k_acc, const float max_spd, float& out_yaw, float& out_wish )
	{
		const float c0       = closing_vel( sf, v );
		const float al0      = v.m_x * tangent.m_x + v.m_y * tangent.m_y;
		const float crop     = duck ? k_duck_crop : 1.f;
		const float wish_cap = std::min( k_wish_max * crop, max_spd );
		const float delta_c  = c_target - c0;

		if ( wish_cap > 0.f && k_acc > 0.f && std::fabsf( delta_c ) >= 1e-4f ) {
			const auto aw = n_tb::wallstrafe::aligned_wish( c0, al0, delta_c, wish_cap, k_acc );
			if ( aw.gain > 0.f ) {
				const float wx = ( -sf.n_xy.m_x * aw.into + tangent.m_x * aw.along ) / crop;
				const float wy = ( -sf.n_xy.m_y * aw.into + tangent.m_y * aw.along ) / crop;
				const float w  = std::hypot( wx, wy );
				if ( std::isfinite( w ) && w > 1e-4f ) {
					out_wish = std::min( w, k_wish_max );
					out_yaw  = std::remainderf( rad2deg( std::atan2f( wy, wx ) ), 360.f );
					return true;
				}
			}
		}

		press_closing( sf, c0, c_target, duck, k_acc, out_yaw, out_wish );
		return false;
	}

	constexpr float k_turn_share = 0.45f; /* most of your speed the travel turns into the slope before it meets it */

	/* closing past 30 only comes out of turning the travel in */
	void closing_move( const surf_surface_t& sf, const c_vector& tangent, const c_vector& v, const float c_target, const bool duck, const float k_acc,
	                   const float max_spd, float& out_yaw, float& out_wish )
	{
		const float c0 = closing_vel( sf, v );
		if ( c_target > 30.f && c_target > c0 + 0.01f )
			turn_closing( sf, v, c_target - c0, duck, k_acc, out_yaw, out_wish );
		else
			make_wallstrafe_move( sf, tangent, v, c_target, duck, k_acc, max_spd, out_yaw, out_wish );
	}

	/* that closing, and no faster along than this. false = not slower in one press */
	bool brake_move( const surf_surface_t& sf, const c_vector& tangent, const c_vector& v, const float c_target, const float al_max, const bool duck,
	                 const float k_acc, const float max_spd, float& out_yaw, float& out_wish )
	{
		const float crop = duck ? k_duck_crop : 1.f;
		const float cap  = 0.98f * k_acc * std::min( k_wish_max * crop, max_spd * crop );
		const float al0  = v.m_x * tangent.m_x + v.m_y * tangent.m_y;
		const float into = c_target - closing_vel( sf, v );
		if ( al0 <= al_max || std::fabsf( into ) >= cap )
			return false;
		const float al = al0 - std::min( al0 - al_max, std::sqrtf( cap * cap - into * into ) );
		const auto out = [ & ]( const float c, const float t ) { return c * -sf.n_xy.m_x + t * tangent.m_x; };
		const auto oup = [ & ]( const float c, const float t ) { return c * -sf.n_xy.m_y + t * tangent.m_y; };
		return surf_steer::air_press( v.m_x, v.m_y, out( c_target, al ), oup( c_target, al ), k_acc, max_spd * crop, crop, [ & ]( const float x, const float y ) {
			out_wish = std::min( std::hypot( x, y ), k_wish_max );
			out_yaw  = rad2deg( std::atan2f( y, x ) );
			return true;
		} );
	}

	bool crossing_ticks( const float top_z, float z, float vz, const float off, const float pin, const float dt,
	                     int& k_out, float& f0_out, float* zc_out = nullptr )
	{
		for ( int k = 0; k < 256; ++k ) {
			volatile float v1 = vz + pin;
			volatile float dz = dt * v1;
			volatile float z1 = z + dz;
			volatile float c  = z + off;
			volatile float a  = top_z - c;
			a                 = a + off;
			if ( a >= 0.f && v1 <= 0.f )
				return false;
			volatile float dlt = z1 - z;
			if ( a < 0.f && !( dlt > a ) ) {
				volatile float ae  = a + k_dist_eps;
				volatile float inv = 1.f / dlt;
				f0_out             = ae * inv;
				k_out              = k;
				if ( zc_out )
					*zc_out = z;
				return true;
			}
			z  = z1;
			vz = v1 + pin;
		}
		return false;
	}

	/* Ported edge-guide & late braking math (edge_surf_core.h) so any-height drops arrive cleanly at the lip. */
	float ls_stop_speed( const float r, const float a, const float dt )
	{
		const float ar = std::fabsf( r );
		const float k  = std::floorf( ( std::sqrtf( 1.f + 8.f * ar / std::max( a * dt, 1e-6f ) ) - 1.f ) * 0.5f );
		return ( r >= 0.f ? 1.f : -1.f ) * ( ar / ( ( k + 1.f ) * dt ) + k * a * 0.5f );
	}

	float ls_profile_step( const float r, const float w, const float ap, const float a, const float dt )
	{
		const float up = std::min( w + a, std::max( w, 30.f ) );
		const float dn = std::max( w - a, std::min( w, -30.f ) );
		return std::clamp( ls_stop_speed( r, ap, dt ), dn, up );
	}

	bool ls_in_window( const float r, const float w, const float park, const float a, const float dt )
	{
		return std::fabsf( r ) / dt <= park && std::fabsf( std::clamp( r / dt, -park, park ) - w ) <= a;
	}

	int ls_profile_ticks( float r, float w, const float ap, const float a, const float park, const float dt, const int n, const float r_min )
	{
		for ( int t = 0; t <= n; ++t ) {
			if ( ls_in_window( r, w, park, a, dt ) )
				return t;
			w = ls_profile_step( r, w, ap, a, dt );
			r -= w * dt;
			if ( r <= r_min )
				return -1;
		}
		return -1;
	}

	float ls_late_up( const float c, const float a, const float d )
	{
		return std::max( { c, std::min( c + a, 30.f ), c + d } );
	}

	float ls_late_max( const int n, float c, const float a, const float d )
	{
		float s = 0.f;
		for ( int j = n; j >= 1; --j ) {
			c = ls_late_up( c, a, d );
			s += std::min( c, a * static_cast< float >( j ) - 1.f );
		}
		return s;
	}

	float ls_late_min( const int n, const float c, const float a )
	{
		float s = 0.f;
		for ( int i = 1; i <= n; ++i )
			s += std::max( c - a * static_cast< float >( i ), 0.f );
		return s;
	}

	struct ls_guide_t {
		char act = 'F';
		float v  = 0.f;
	};

	ls_guide_t ls_late( const float err, const float cl, const float vxy, const int k, const float a, const float turn, const float dt )
	{
		if ( k < 2 || !( err > 0.f ) )
			return { };
		const float G  = err / dt;
		const float d  = ( turn > 0.f && vxy > 30.f )
		                     ? std::min( std::min( vxy * std::tanf( turn / k_rad ), 30.f ), a ) * std::sqrtf( std::max( vxy * vxy - cl * cl, 0.f ) ) / vxy
		                     : 0.f;
		const float x0 = std::max( cl - a, 0.f );
		const float x1 = std::min( ls_late_up( cl, a, d ), a * static_cast< float >( k ) - 1.f );
		const auto reach = [ & ]( const float x ) { return G - x <= ls_late_max( k - 1, x, a, d ); };
		const auto room  = [ & ]( const float x, const float b ) { return G - x >= ls_late_min( k - 1, x, b ); };
		if ( !( x0 <= x1 ) || !reach( x1 ) || !room( x0, a ) )
			return { };

		const auto edge = [ & ]( const bool rising, const float b ) {
			const auto ok = [ & ]( const float x ) { return rising ? reach( x ) : room( x, b ); };
			if ( ok( rising ? x0 : x1 ) )
				return rising ? x0 : x1;
			float p = x0, q = x1;
			for ( int i = 0; i < 24; ++i ) {
				const float m = 0.5f * ( p + q );
				( ok( m ) == rising ? q : p ) = m;
			}
			return rising ? q : p;
		};
		const float lo = edge( true, a ), hi = edge( false, a );
		if ( lo > hi )
			return ( lo - hi ) * dt < 1e-3f ? ls_guide_t{ 'L', hi } : ls_guide_t{ };
		return { 'L', std::clamp( edge( false, 0.75f * a ), lo, hi ) };
	}

	ls_guide_t ls_guide( const float err, const float gap, const float r_min, const float v_old, const float vxy, const int kc,
	                     const float authority, const float turn, const float reach, const bool owned, const float ipt )
	{
		constexpr float k_park_speed = 25.f;
		const float park             = std::min( k_park_speed, authority );
		const float v_park           = std::clamp( err / ipt, -park, park );
		const bool settles           = std::fabsf( v_park - v_old ) <= authority;
		if ( std::fabsf( err ) / ipt <= park && settles )
			return { 'K', v_park };
		if ( turn > 0.f && vxy > 30.f ) {
			const auto d_at = [ & ]( const float ww ) {
				return std::min( std::min( vxy * std::tanf( turn / k_rad ), 30.f ), authority ) * std::sqrtf( std::max( vxy * vxy - ww * ww, 0.f ) ) / vxy;
			};
			const float d = d_at( v_old );
			if ( d >= 1.f ) {
				const float ae       = std::fabsf( err );
				const int k          = static_cast< int >( std::floorf( ( std::sqrtf( 1.f + 8.f * ae / ( d * ipt ) ) - 1.f ) * 0.5f ) );
				const float vs       = ( err >= 0.f ? 1.f : -1.f ) * ( ae / ( static_cast< float >( k + 1 ) * ipt ) + static_cast< float >( k ) * d * 0.5f );
				const auto d_reaches = [ & ] {
					float rr = err, ww = v_old;
					for ( int t = 0; t < kc; ++t ) {
						if ( ls_in_window( rr, ww, park, authority, ipt ) )
							return true;
						ww = std::clamp( ls_stop_speed( rr, d, ipt ), ww - d, ww + d );
						rr -= ww * ipt;
						if ( rr <= r_min )
							return false;
					}
					return false;
				};
				const float d2_cap   = std::min( 60.f, 0.24f * vxy );
				const auto d2_target = [ & ]( const float rr, const float ww ) {
					return std::min( ls_stop_speed( rr, 0.75f * authority, ipt ), std::max( ww, d2_cap ) );
				};
				const auto d2_reaches = [ & ] {
					float rr = err, ww = v_old;
					for ( int t = 0; t <= kc - 3 && rr > r_min; ++t ) {
						if ( ls_in_window( rr, ww, park, authority, ipt ) )
							return true;
						const float g = d2_target( rr, ww ), dd = d_at( ww );
						ww = g > ww + 0.5f * dd ? std::min( ww + dd, g ) : ls_profile_step( rr, ww, 0.75f * authority, authority, ipt );
						rr -= ww * ipt;
					}
					return false;
				};
				const bool d1 = static_cast< float >( k + 1 ) + std::fabsf( vs - v_old ) / d <= static_cast< float >( kc - 1 ) && d_reaches( );
				const bool d2 = !d1 && err > 0.f && kc >= 3 && d2_target( err, v_old ) > v_old + 0.5f * d && d2_reaches( );
				if ( d1 || d2 )
					return { 'D', d1 ? std::clamp( vs, v_old - d, v_old + d ) - v_old : std::min( d2_target( err, v_old ) - v_old, d ) };
			}
		}
		if ( gap <= reach && std::fabsf( err ) / ( std::max( kc - 4, 1 ) * ipt ) <= park ) {
			const float v_drift = std::clamp( err / ( std::max( kc - 4, 1 ) * ipt ), -park, park );
			if ( std::fabsf( v_drift - v_old ) <= authority )
				return { 'K', v_drift };
		}
		if ( ( gap <= reach || owned || ( v_old > 0.f && v_old * ipt * static_cast< float >( kc ) >= err ) ) && kc >= 3 &&
		     ls_profile_ticks( err, v_old, 0.75f * authority, authority, park, ipt, kc - 3, r_min ) >= 0 )
			return { 'S', ls_profile_step( err, v_old, 0.75f * authority, authority, ipt ) };
		return { };
	}

	/* Walk inward along -n_xy from a surf slope hit to locate the exact bevel-to-flat-top lip (calibrated
	   against the player's collision box) or the highest surfable ridge point along that orientation. */
	void find_surf_lip( ls_filter_t& filter, const c_vector& hit_end, const c_vector& hit_n,
	                    const c_vector& trace_mins, const c_vector& trace_maxs,
	                    const c_vector& player_mins, const c_vector& player_maxs,
	                    const bool is_hull_hit, surf_surface_t& out )
	{
		const c_vector base_nxy = horiz_unit( hit_n );
		if ( base_nxy.length_2d( ) < 0.5f )
			return;

		const float trace_ext = -( std::min( base_nxy.m_x * trace_mins.m_x, base_nxy.m_x * trace_maxs.m_x ) +
		                           std::min( base_nxy.m_y * trace_mins.m_y, base_nxy.m_y * trace_maxs.m_y ) );
		c_vector surf_pt = is_hull_hit
		                       ? c_vector( hit_end.m_x - base_nxy.m_x * trace_ext, hit_end.m_y - base_nxy.m_y * trace_ext, hit_end.m_z )
		                       : hit_end;

		float cur_z      = hit_end.m_z;
		float s_surf     = 0.f;
		float s_end      = -1.f; /* first sample past the slope */
		bool seen_surf   = !is_hull_hit;
		/* a 2u step in climbs 2 nh / nz: past 6u under nz .32, the walk lost the slope there and called that its top */
		const float up = std::max( 6.f, 2.5f * std::sqrtf( 1.f - hit_n.m_z * hit_n.m_z ) / hit_n.m_z );

		const auto trace_down = [ & ]( const float s, const float z_hi, const float z_lo, trace_t& tr ) {
			const float x = surf_pt.m_x - base_nxy.m_x * s;
			const float y = surf_pt.m_y - base_nxy.m_y * s;
			ray_t ray( c_vector( x, y, z_hi ), c_vector( x, y, z_lo ) );
			g_interfaces.m_engine_trace->trace_ray( ray, mask_playersolid, &filter, &tr );
		};
		const auto on_slope = [ & ]( const trace_t& tr ) {
			if ( tr.m_start_solid || tr.m_fraction >= 1.f || botox_is_ladder_trace( tr ) || !is_surf_normal( tr.m_plane.m_normal ) )
				return false;
			const c_vector hn = horiz_unit( tr.m_plane.m_normal );
			return hn.m_x * base_nxy.m_x + hn.m_y * base_nxy.m_y >= 0.85f;
		};

		/* first / last hull width of a slope: the centre is past its end, the lip is read off a column still on it ( else the contact height read as the top ) */
		if ( is_hull_hit ) {
			const c_vector mid = surf_pt, tang( -base_nxy.m_y, base_nxy.m_x, 0.f );
			const float side   = std::max( std::fabsf( tang.m_x * trace_maxs.m_x ) + std::fabsf( tang.m_y * trace_maxs.m_y ), 1.f ) - 0.25f;
			const auto on      = [ & ]( const float off ) {
				surf_pt = mid + tang * off;
				for ( float s = 0.f; s <= 10.f; s += 2.f ) {
					trace_t tr{ };
					trace_down( s, cur_z + up, cur_z - 12.f, tr );
					if ( on_slope( tr ) )
						return true;
				}
				return false;
			};
			bool got = on( 0.f );
			for ( float off = 6.f; !got && off < side + 6.f; off += 6.f )
				got = on( std::min( off, side ) ) || on( -std::min( off, side ) );
			if ( !got )
				surf_pt = mid;
		}
		c_vector best_pt = surf_pt;
		c_vector best_n  = hit_n;

		for ( float s = 0.f; s <= 32.f; s += 2.f ) {
			trace_t tr{ };
			trace_down( s, cur_z + up, cur_z - 12.f, tr );
			if ( !on_slope( tr ) ) {
				if ( !seen_surf && s <= 10.f && !tr.m_start_solid && !botox_is_ladder_trace( tr ) &&
				     !( tr.m_fraction < 1.f && tr.m_plane.m_normal.m_z >= k_surf_nz_max ) )
					continue;
				s_end = s;
				break;
			}
			seen_surf = true;
			s_surf    = s;
			cur_z     = tr.m_end.m_z;
			best_pt   = tr.m_end;
			best_n    = tr.m_plane.m_normal;
		}

		/* the 2u samples stop up to 4u under a steep lip: bisect where the slope ends, else the lip jumps about every tick */
		for ( float lo = s_surf, hi = s_end; s_end >= 0.f && hi - lo > 1e-3f; ) {
			const float mid = 0.5f * ( lo + hi );
			trace_t tr{ };
			trace_down( mid, cur_z + up, cur_z - 12.f, tr );
			if ( on_slope( tr ) ) {
				lo      = mid;
				cur_z   = tr.m_end.m_z;
				best_pt = tr.m_end;
				best_n  = tr.m_plane.m_normal;
			} else
				hi = mid;
		}

		out.found        = true;
		out.has_flat_top = false;
		out.n            = best_n;
		out.n_xy         = horiz_unit( best_n );
		out.lip_pos      = best_pt;
		out.top_z        = best_pt.m_z;
		out.lip_d        = best_pt.m_x * out.n_xy.m_x + best_pt.m_y * out.n_xy.m_y;
		if ( s_end < 0.f )
			return;

		/* a hull set down on the lip: a flat top, or a sharp ridge's own top bevel ( a box brush's axial sides are solid to a hull ). both stop the
		   fall with a z only clip = the lip pin. the edge = where the down sweep stops reading walkable */
		const c_vector n_xy    = out.n_xy;
		const float player_ext = -( std::min( n_xy.m_x * player_mins.m_x, n_xy.m_x * player_maxs.m_x ) +
		                            std::min( n_xy.m_y * player_mins.m_y, n_xy.m_y * player_maxs.m_y ) );
		const c_vector base( best_pt.m_x + n_xy.m_x * player_ext, best_pt.m_y + n_xy.m_y * player_ext, best_pt.m_z );
		const auto stands = [ & ]( const float h, float& z ) {
			trace_t tr{ };
			ray_t ray( c_vector( base.m_x + n_xy.m_x * h, base.m_y + n_xy.m_y * h, base.m_z + 2.5f ),
			           c_vector( base.m_x + n_xy.m_x * h, base.m_y + n_xy.m_y * h, base.m_z - 2.5f ), player_mins, player_maxs );
			g_interfaces.m_engine_trace->trace_ray( ray, mask_playersolid, &filter, &tr );
			z = tr.m_end.m_z - k_dist_eps;
			return !tr.m_start_solid && tr.m_fraction < 1.f && !botox_is_ladder_trace( tr ) && tr.m_plane.m_normal.m_z >= k_surf_nz_max;
		};
		float h_lo = -0.5f, h_hi = 1.f, z_top = 0.f, z = 0.f;
		if ( !stands( h_lo, z_top ) )
			return;
		for ( int it = 0; it < 15; ++it ) {
			const float mid = 0.5f * ( h_lo + h_hi );
			if ( stands( mid, z ) ) {
				h_lo  = mid;
				z_top = z; /* the top right at the lip: it may slope */
			} else
				h_hi = mid;
		}
		out.has_flat_top = true;
		out.top_z        = z_top;
		out.lip_pos      = c_vector( best_pt.m_x + n_xy.m_x * h_hi, best_pt.m_y + n_xy.m_y * h_hi, z_top );
		out.lip_d        = out.lip_pos.m_x * n_xy.m_x + out.lip_pos.m_y * n_xy.m_y;
	}

	bool probe_flank_around_flat( ls_filter_t& filter, const c_vector& flat_pt,
	                              const c_vector& player_mins, const c_vector& player_maxs, surf_surface_t& out )
	{
		constexpr float k_two_pi         = 6.2831853f;
		static constexpr float k_radii[] = { 4.f, 8.f, 12.f, 16.f, 22.f, 30.f, 38.f };

		bool found      = false;
		float best_z    = -FLT_MAX;
		c_vector best_p = { };
		c_vector best_n = { };

		for ( const float r : k_radii ) {
			for ( int i = 0; i < 16; ++i ) {
				const float a = static_cast< float >( i ) * ( k_two_pi / 16.f );
				const float x = flat_pt.m_x + std::cosf( a ) * r;
				const float y = flat_pt.m_y + std::sinf( a ) * r;

				trace_t tr{ };
				ray_t ray( c_vector( x, y, flat_pt.m_z + 2.f ), c_vector( x, y, flat_pt.m_z - 28.f ) );
				g_interfaces.m_engine_trace->trace_ray( ray, mask_playersolid, &filter, &tr );

				if ( tr.m_start_solid || tr.m_fraction >= 1.f || botox_is_ladder_trace( tr ) )
					continue;
				if ( !is_surf_normal( tr.m_plane.m_normal ) )
					continue;

				if ( !found || tr.m_end.m_z > best_z ) {
					found  = true;
					best_z = tr.m_end.m_z;
					best_p = tr.m_end;
					best_n = tr.m_plane.m_normal;
				}
			}
			if ( found )
				break;
		}

		if ( !found )
			return false;

		find_surf_lip( filter, best_p, best_n, c_vector{ }, c_vector{ }, player_mins, player_maxs, false, out );
		return out.found;
	}

	/* the hull's reach along the lip, centre to side */
	float along_ext( const surf_surface_t& sf, const c_vector& maxs )
	{
		return std::fabsf( sf.n_xy.m_y ) * maxs.m_x + std::fabsf( sf.n_xy.m_x ) * maxs.m_y;
	}

	/* a point of the slope this far along ( -ny, nx ) and this far out from the lip line, looked for around height z. z = where it is */
	bool slope_at( ls_filter_t& filter, const surf_surface_t& sf, const float along, const float out, float& z )
	{
		const float d = sf.lip_d + out;
		const c_vector p( sf.n_xy.m_x * d - sf.n_xy.m_y * along, sf.n_xy.m_y * d + sf.n_xy.m_x * along, z );
		trace_t tr{ };
		ray_t ray( c_vector( p.m_x, p.m_y, p.m_z + 10.f ), c_vector( p.m_x, p.m_y, p.m_z - 22.f ) );
		g_interfaces.m_engine_trace->trace_ray( ray, mask_playersolid, &filter, &tr );
		if ( tr.m_start_solid || tr.m_fraction >= 1.f || botox_is_ladder_trace( tr ) || !is_surf_normal( tr.m_plane.m_normal ) )
			return false;
		const c_vector hn = horiz_unit( tr.m_plane.m_normal );
		if ( hn.m_x * sf.n_xy.m_x + hn.m_y * sf.n_xy.m_y < 0.85f )
			return false;
		z = tr.m_end.m_z;
		return true;
	}

	/* where the slope starts and ends along ( -ny, nx ). one walk a slope. the last few kept: a kept lip slid to where you are can't be walked again */
	struct slope_run_t {
		c_vector n_xy = { };
		float lip_d = 0.f, top = 0.f, a0 = 0.f, a1 = -1.f;
	};
	slope_run_t slope_run( ls_filter_t& filter, const surf_surface_t& sf )
	{
		constexpr float k_out = 1.5f; /* slopes 10u tall and steep end 4u out */
		static slope_run_t s_runs[ 4 ];
		static int s_next = 0;
		float a           = sf.lip_pos.m_y * sf.n_xy.m_x - sf.lip_pos.m_x * sf.n_xy.m_y;
		const slope_run_t* same = nullptr;
		for ( const slope_run_t& r : s_runs ) {
			if ( r.a1 < r.a0 || std::fabsf( sf.lip_d - r.lip_d ) >= 0.1f || std::fabsf( sf.top_z - r.top ) >= 0.5f ||
			     sf.n_xy.m_x * r.n_xy.m_x + sf.n_xy.m_y * r.n_xy.m_y <= 0.9999f )
				continue;
			if ( a >= r.a0 && a <= r.a1 )
				return r;
			const auto off = [ & ]( const slope_run_t& q ) { return std::max( q.a0 - a, a - q.a1 ); };
			if ( !same || off( r ) < off( *same ) )
				same = &r;
		}
		const float z0 = sf.top_z - k_out * std::sqrtf( 1.f - sf.n.m_z * sf.n.m_z ) / sf.n.m_z;
		float z        = z0;
		if ( !slope_at( filter, sf, a, k_out, z ) ) {
			if ( same )
				return *same;
			bool got = false;
			for ( float off = 8.f; !got && off <= 64.f; off += 8.f ) {
				for ( const float at : { a + off, a - off } ) {
					if ( z = z0; !got && slope_at( filter, sf, at, k_out, z ) ) {
						a   = at;
						got = true;
					}
				}
			}
			if ( !got )
				return { sf.n_xy, sf.lip_d, sf.top_z, a, a };
		}
		slope_run_t& run = s_runs[ s_next++ & 3 ];
		run              = { sf.n_xy, sf.lip_d, sf.top_z, a, a };
		for ( const float dir : { -1.f, 1.f } ) {
			float on = 0.f, off = 0.f;
			z = z0;
			for ( float s = 12.f; off == 0.f && s <= 600.f; s += 12.f )
				( slope_at( filter, sf, a + dir * s, k_out, z ) ? on : off ) = s;
			while ( off - on > 0.2f ) {
				const float mid = 0.5f * ( on + off );
				( slope_at( filter, sf, a + dir * mid, k_out, z ) ? on : off ) = mid;
			}
			( dir < 0.f ? run.a0 : run.a1 ) = a + dir * on;
		}
		return run;
	}

	/* the slope that goes on around the end of this one, looked for level with your feet: a roof's faces meet on a hip that runs down and out.
	   off = hull off that face, 0 = on it. outside corners only ( the one inside pair on 12 maps is too steep to hold ) */
	bool next_slope( ls_filter_t& filter, const surf_surface_t& sf, const c_vector& tangent, const c_vector& o, const float left, const c_vector& mins, const c_vector& maxs,
	                 surf_surface_t& out, c_vector& out_tangent, float& off, float& facing )
	{
		const float z    = o.m_z - 1.f;
		const float face = sf.lip_d + ( sf.top_z - z ) * sf.n.m_z / std::sqrtf( 1.f - sf.n.m_z * sf.n.m_z ); /* this face, that high */
		const float at   = o.m_x * tangent.m_x + o.m_y * tangent.m_y;
		const auto look  = [ & ]( const float in, const float from ) {
			const float d = face - in;
			const c_vector a( sf.n_xy.m_x * d + tangent.m_x * ( at + from ), sf.n_xy.m_y * d + tangent.m_y * ( at + from ), z );
			const c_vector b( sf.n_xy.m_x * d + tangent.m_x * ( at - 40.f ), sf.n_xy.m_y * d + tangent.m_y * ( at - 40.f ), z );
			trace_t tr{ };
			ray_t ray( a, b );
			g_interfaces.m_engine_trace->trace_ray( ray, mask_playersolid, &filter, &tr );
			if ( tr.m_start_solid || tr.m_fraction >= 1.f || botox_is_ladder_trace( tr ) || !is_surf_normal( tr.m_plane.m_normal ) )
				return false;
			const c_vector& n = tr.m_plane.m_normal;
			const c_vector hn = horiz_unit( n );
			facing            = hn.m_x * tangent.m_x + hn.m_y * tangent.m_y;
			if ( facing < 0.4f )
				return false;
			off = ( o.m_x - tr.m_end.m_x ) * n.m_x + ( o.m_y - tr.m_end.m_y ) * n.m_y + ( o.m_z - tr.m_end.m_z ) * n.m_z +
			      std::min( n.m_x * mins.m_x, n.m_x * maxs.m_x ) + std::min( n.m_y * mins.m_y, n.m_y * maxs.m_y );
			find_surf_lip( filter, tr.m_end, n, c_vector{ }, c_vector{ }, mins, maxs, false, out );
			out_tangent = c_vector( -out.n_xy.m_y, out.n_xy.m_x, 0.f );
			if ( out_tangent.m_x * sf.n_xy.m_x + out_tangent.m_y * sf.n_xy.m_y > 0.f )
				out_tangent = out_tangent * -1.f;
			return true;
		};
		const float edge = std::max( left, 0.f );
		for ( const float in : { 4.f, 14.f } )
			if ( look( in, edge + 64.f ) || look( in, edge + 16.f ) )
				return true;
		return false;
	}

	/* does the fall come down on this slope: over it when the feet pass the lip, or ( out.entry ) lower, in over its near end */
	bool arrival_ok( ls_filter_t& filter, surf_surface_t& sf, const c_vector& o0, const c_vector& v0, const c_vector& maxs, const float grav, const float pin, const float dt )
	{
		if ( !sf.found )
			return false;
		sf.entry = 0.f;
		int k    = 0;
		float f0 = 0.f;
		if ( o0.m_z > sf.top_z + 4.f && !crossing_ticks( sf.top_z, o0.m_z, v0.m_z, maxs.m_z * 0.5f, pin, dt, k, f0 ) )
			return false;
		const slope_run_t run = slope_run( filter, sf );
		const float ext = along_ext( sf, maxs ) - 0.5f, lo = run.a0 - ext, hi = run.a1 + ext;
		const float a0  = o0.m_y * sf.n_xy.m_x - o0.m_x * sf.n_xy.m_y;
		const float u   = v0.m_y * sf.n_xy.m_x - v0.m_x * sf.n_xy.m_y;
		const float at  = a0 + u * ( static_cast< float >( k ) + std::clamp( f0, 0.f, 1.f ) ) * dt;
		if ( ( at >= lo && at <= hi ) || ( k <= 1 && a0 >= lo && a0 <= hi ) )
			return true;
		const float dist = u > 0.f ? lo - a0 : a0 - hi;
		if ( dist <= 0.f || std::fabsf( u ) < 30.f || dist > std::fabsf( u ) )
			return false;
		const float te = dist / std::fabsf( u );
		const float ze = o0.m_z + v0.m_z * te - 0.5f * grav * te * te, down = sf.top_z - ze;
		float z        = ze;
		if ( down < 0.f || !slope_at( filter, sf, u > 0.f ? run.a0 + 4.f : run.a1 - 4.f, down * sf.n.m_z / std::max( std::sqrtf( 1.f - sf.n.m_z * sf.n.m_z ), 0.1f ), z ) )
			return false;
		sf.entry = te;
		return true;
	}

	/* a kept lip, slid along to where you are */
	surf_surface_t slid_lip( const surf_surface_t& lip, const c_vector& o )
	{
		surf_surface_t out = lip;
		const float ds     = ( o.m_y - lip.lip_pos.m_y ) * lip.n_xy.m_x - ( o.m_x - lip.lip_pos.m_x ) * lip.n_xy.m_y;
		out.lip_pos        = c_vector( lip.lip_pos.m_x - lip.n_xy.m_y * ds, lip.lip_pos.m_y + lip.n_xy.m_x * ds, lip.top_z );
		return out;
	}

	surf_surface_t scan_surf_surface( c_base_entity* local, const c_vector& o0, const c_vector& v0,
	                                  const float range, const float dt, const float grav, const float pin )
	{
		surf_surface_t out;
		auto* col = local->get_collideable( );
		if ( !col )
			return out;

		ls_filter_t filter( local );
		const c_vector mins = col->get_obb_mins( );
		const c_vector maxs = col->get_obb_maxs( );

		/* 1. Immediate hull checks: downward + 8 horizontal sweeps around the player's current box. */
		trace_t dn{ };
		{
			ray_t dn_ray( o0, c_vector( o0.m_x, o0.m_y, o0.m_z - 10.f ), mins, maxs );
			g_interfaces.m_engine_trace->trace_ray( dn_ray, mask_playersolid, &filter, &dn );
			if ( !dn.m_start_solid && dn.m_fraction < 1.f && !botox_is_ladder_trace( dn ) && is_surf_normal( dn.m_plane.m_normal ) ) {
				find_surf_lip( filter, dn.m_end, dn.m_plane.m_normal, mins, maxs, mins, maxs, true, out );
				out.touching = dn.m_fraction * 10.f <= 2.5f;
				out.hit_tick = 0;
				return out;
			}
		}

		{
			constexpr float k_two_pi = 6.2831853f;
			float best_frac          = 1.f;
			trace_t best_tr{ };
			bool has_horiz = false;
			for ( const float dz : { 0.f, -4.f, 4.f } ) {
				for ( int i = 0; i < 8; ++i ) {
					const float a = static_cast< float >( i ) * ( k_two_pi / 8.f );
					const c_vector dir( std::cosf( a ), std::sinf( a ), 0.f );
					trace_t tr{ };
					ray_t ray( c_vector( o0.m_x, o0.m_y, o0.m_z + dz ),
					           c_vector( o0.m_x + dir.m_x * 16.f, o0.m_y + dir.m_y * 16.f, o0.m_z + dz ), mins, maxs );
					g_interfaces.m_engine_trace->trace_ray( ray, mask_playersolid, &filter, &tr );
					if ( !tr.m_start_solid && tr.m_fraction < best_frac && !botox_is_ladder_trace( tr ) && is_surf_normal( tr.m_plane.m_normal ) ) {
						best_frac = tr.m_fraction;
						best_tr   = tr;
						has_horiz = true;
					}
				}
			}
			if ( has_horiz ) {
				find_surf_lip( filter, best_tr.m_end, best_tr.m_plane.m_normal, mins, maxs, mins, maxs, true, out );
				out.touching = best_frac * 16.f <= 2.5f;
				out.hit_tick = 0;
				return out;
			}
		}

		if ( !dn.m_start_solid && dn.m_fraction < 1.f && !botox_is_ladder_trace( dn ) && dn.m_plane.m_normal.m_z >= k_surf_nz_max ) {
			if ( probe_flank_around_flat( filter, dn.m_end, mins, maxs, out ) && std::fabsf( out.top_z - dn.m_end.m_z ) <= 6.f ) {
				out.touching = dn.m_fraction * 10.f <= 3.5f;
				out.hit_tick = 0;
				return out;
			}
			out = surf_surface_t{ };
		}

		/* 2. Full ballistic parabola scan - handles drops from ANY jump or roof height up to 120 ticks. */
		const c_vector wide_mins( mins.m_x - 18.f, mins.m_y - 18.f, mins.m_z );
		const c_vector wide_maxs( maxs.m_x + 18.f, maxs.m_y + 18.f, maxs.m_z );

		constexpr int k_seg    = 4;
		constexpr int k_max_t  = 120;
		bool blocked_flat_void = false;

		/* second pass = a slope further off the fall path, still inside what steering covers */
		for ( const float pad : { 18.f, 44.f } ) {
		c_vector p      = o0;
		c_vector v      = v0;
		const bool far_ = pad > 18.f;
		if ( far_ && v0.m_z > 60.f )
			break;
		for ( int t = 0; t < k_max_t; t += k_seg ) {
			const float seg_t = static_cast< float >( k_seg ) * dt;
			const c_vector next( p.m_x + v.m_x * seg_t, p.m_y + v.m_y * seg_t, p.m_z + v.m_z * seg_t - 0.5f * grav * seg_t * seg_t );
			v.m_z -= grav * seg_t;

			trace_t tr{ };
			c_vector used_mins( mins.m_x - pad, mins.m_y - pad, mins.m_z );
			c_vector used_maxs( maxs.m_x + pad, maxs.m_y + pad, maxs.m_z );
			ray_t wide_ray( p, next, used_mins, used_maxs );
			g_interfaces.m_engine_trace->trace_ray( wide_ray, mask_playersolid, &filter, &tr );
			if ( tr.m_start_solid && far_ )
				break;
			if ( tr.m_start_solid ) {
				tr        = trace_t{ };
				used_mins = mins;
				used_maxs = maxs;
				ray_t slim_ray( p, next, mins, maxs );
				g_interfaces.m_engine_trace->trace_ray( slim_ray, mask_playersolid, &filter, &tr );
			}

			if ( !tr.m_start_solid && tr.m_fraction < 1.f && !botox_is_ladder_trace( tr ) ) {
				const int hit_t = t + std::max( 0, static_cast< int >( std::floorf( tr.m_fraction * static_cast< float >( k_seg ) ) ) );
				if ( is_surf_normal( tr.m_plane.m_normal ) ) {
					find_surf_lip( filter, tr.m_end, tr.m_plane.m_normal, used_mins, used_maxs, mins, maxs, true, out );
					if ( std::fabsf( lip_gap( out, o0, mins, maxs ) ) <= range &&
					     arrival_ok( filter, out, o0, v0, maxs, grav, pin, dt ) ) {
						out.hit_tick = hit_t;
						return out;
					}
					out = surf_surface_t{ };
					if ( far_ )
						break;
				} else if ( tr.m_plane.m_normal.m_z >= k_surf_nz_max ) {
					if ( probe_flank_around_flat( filter, tr.m_end, mins, maxs, out ) &&
					     std::fabsf( out.top_z - tr.m_end.m_z ) <= 12.f &&
					     std::fabsf( lip_gap( out, o0, mins, maxs ) ) <= range &&
					     arrival_ok( filter, out, o0, v0, maxs, grav, pin, dt ) ) {
						out.hit_tick = hit_t;
						return out;
					}
					out               = surf_surface_t{ };
					blocked_flat_void = true;
					break;
				}
			}

			p = next;
		}
		}

		/* 3. Fallback vertical drop scan directly underneath current position within range (falling only). */
		if ( !blocked_flat_void && v0.m_z < -30.f ) {
			trace_t fr{ };
			c_vector used_mins = wide_mins;
			c_vector used_maxs = wide_maxs;
			ray_t far_ray( o0, c_vector( o0.m_x, o0.m_y, o0.m_z - 900.f ), wide_mins, wide_maxs );
			g_interfaces.m_engine_trace->trace_ray( far_ray, mask_playersolid, &filter, &fr );
			if ( fr.m_start_solid ) {
				fr        = trace_t{ };
				used_mins = mins;
				used_maxs = maxs;
				ray_t slim_far( o0, c_vector( o0.m_x, o0.m_y, o0.m_z - 900.f ), mins, maxs );
				g_interfaces.m_engine_trace->trace_ray( slim_far, mask_playersolid, &filter, &fr );
			}

			if ( !fr.m_start_solid && fr.m_fraction < 1.f && !botox_is_ladder_trace( fr ) ) {
				bool ok = false;
				if ( is_surf_normal( fr.m_plane.m_normal ) ) {
					find_surf_lip( filter, fr.m_end, fr.m_plane.m_normal, used_mins, used_maxs, mins, maxs, true, out );
					ok = out.found;
				} else if ( fr.m_plane.m_normal.m_z >= k_surf_nz_max ) {
					ok = probe_flank_around_flat( filter, fr.m_end, mins, maxs, out ) && std::fabsf( out.top_z - fr.m_end.m_z ) <= 40.f;
				}
				if ( ok && std::fabsf( lip_gap( out, o0, mins, maxs ) ) <= std::min( range, 64.f ) &&
				     arrival_ok( filter, out, o0, v0, maxs, grav, pin, dt ) ) {
					const float d  = std::max( 0.f, o0.m_z - fr.m_end.m_z );
					const float vd = std::max( 0.f, -v0.m_z );
					const float t  = ( -vd + std::sqrtf( vd * vd + 2.f * grav * d ) ) / std::max( grav, 1.f );
					out.hit_tick   = std::max( 3, static_cast< int >( t / std::max( dt, 1e-4f ) ) );
					return out;
				}
				out = surf_surface_t{ };
			}
		}

		/* 4. Airborne fall memory: keep if close laterally and arrival trace confirms same-oriented surf slope. */
		if ( s_mem_lip.found && o0.m_z >= s_mem_lip.top_z - 36.f &&
		     std::fabsf( lip_gap( s_mem_lip, o0, mins, maxs ) ) <= std::min( range, 64.f ) &&
		     arrival_ok( filter, s_mem_lip, o0, v0, maxs, grav, pin, dt ) ) {
			out                   = slid_lip( s_mem_lip, o0 );
			const float d         = std::max( 0.f, o0.m_z - out.top_z );
			const float vd        = std::max( 0.f, -v0.m_z );
			const float t         = ( -vd + std::sqrtf( vd * vd + 2.f * grav * d ) ) / std::max( grav, 1.f );
			out.hit_tick          = std::max( 1, static_cast< int >( t / std::max( dt, 1e-4f ) ) );
			return out;
		}

		return out;
	}

	/* which way along the slope. steer = your keys say it, also against the travel ( brake, then back ). else the travel, keys only from a stand */
	c_vector pick_forward_tangent( const c_vector& n_xy, const c_vector& v0, const float view_yaw, const float user_fwd, const float user_side, const bool steer )
	{
		c_vector t( -n_xy.m_y, n_xy.m_x, 0.f );
		const float tl = std::sqrtf( t.m_x * t.m_x + t.m_y * t.m_y );
		if ( tl < 1e-5f ) {
			const float r = deg2rad( view_yaw );
			return c_vector( std::cosf( r ), std::sinf( r ), 0.f );
		}
		t.m_x /= tl;
		t.m_y /= tl;

		const float now_rt = g_interfaces.m_global_vars_base ? g_interfaces.m_global_vars_base->m_real_time : -1.f;
		const float vr     = deg2rad( view_yaw );

		bool picked = false;
		float dot   = 0.f;

		const float vd = t.m_x * v0.m_x + t.m_y * v0.m_y;
		if ( !steer && std::fabsf( vd ) > 30.f ) {
			dot    = vd;
			picked = true;
		}

		if ( !picked && ( std::fabsf( user_fwd ) > 10.f || std::fabsf( user_side ) > 10.f ) ) {
			const float wx = user_fwd * std::cosf( vr ) + user_side * std::sinf( vr );
			const float wy = user_fwd * std::sinf( vr ) - user_side * std::cosf( vr );
			const float wl = std::sqrtf( wx * wx + wy * wy );
			if ( wl > 1.f ) {
				const float d = t.m_x * ( wx / wl ) + t.m_y * ( wy / wl );
				/* the side you already go: held down to 0.2, a view right at the limit must not flip you every tick */
				const bool same = s_last_tang_time >= 0.f && now_rt - s_last_tang_time < 0.25f && d * ( t.m_x * s_last_tangent.m_x + t.m_y * s_last_tangent.m_y ) > 0.f;
				if ( std::fabsf( d ) > ( same ? 0.2f : 0.35f ) ) {
					dot    = d;
					picked = true;
				}
			}
		}

		if ( !picked && std::fabsf( vd ) > 30.f ) {
			dot    = vd;
			picked = true;
		}

		if ( !picked && s_last_tang_time >= 0.f && now_rt >= s_last_tang_time && now_rt - s_last_tang_time < 0.25f ) {
			const float td = t.m_x * s_last_tangent.m_x + t.m_y * s_last_tangent.m_y;
			if ( std::fabsf( td ) > 0.5f ) {
				dot    = td;
				picked = true;
			}
		}

		if ( !picked )
			dot = t.m_x * std::cosf( vr ) + t.m_y * std::sinf( vr );

		if ( dot < 0.f ) {
			t.m_x = -t.m_x;
			t.m_y = -t.m_y;
		}

		s_last_tangent   = t;
		s_last_tang_time = now_rt;
		return t;
	}

	struct sim_runner_t {
		c_base_entity* local = nullptr;
		int frame            = 0;
		int base_tick        = 0;
		float bounds         = 0.f;

		void restore( )
		{
			g_prediction.restore_entity_to_predicted_frame( frame );
			bounds = g_prediction.m_real_max_speed;
		}

		void step( c_user_cmd& probe, const int tick_offset, const bool lean = true )
		{
			// A rejected landing probe can kick the viewmodel even on a silent landing.
			const c_angle punch = local->get_punch( );
			const c_angle punch_vel = local->get_punch_vel( );
			local->get_tick_base( )         = base_tick + tick_offset;
			g_prediction.m_bounds_max_speed = bounds;
			g_prediction.begin( local, &probe, false, lean );
			g_prediction.end( local );
			local->get_punch( ) = punch;
			local->get_punch_vel( ) = punch_vel;
			bounds                          = g_prediction.m_last_max_speed;
			g_prediction.m_bounds_max_speed = 0.f;
		}
	};

	/* one slope, one hull, in the plane's own terms: s = hull off the stop skin, c = closing, fr = surface friction. the engine's air tick as math:
	   half gravity, press, clip on the plane, half gravity */
	struct slope_t {
		float nh = 0.f, nz = 0.f, top = 0.f, pin = 0.f, dt = 0.f;
		float acc = 0.f;    /* u/s of press a tick at friction 1, this stance */
		float speed = 0.f;  /* xy speed that can turn in while still off the slope, 0 = none */

		struct st_t {
			float s = 0.f, c = 0.f, vz = 0.f, z = 0.f, fr = 1.f;
		};

		/* hull off the lip, 0 = the down sweep stops reading walkable ( lip_gap's zero ) */
		float gap( const st_t& p ) const { return ( p.s + k_dist_eps * nz - ( p.z - top ) * nz ) / nh; }
		float reach_lo( const st_t& p ) const { return p.c - acc * p.fr; }
		/* over the lip height the hull must stay outside the lip, else it lands on it */
		float reach_hi( const st_t& p ) const
		{
			float up        = std::max( p.c, std::min( p.c + acc * p.fr, 30.f ) );
			const float vza = p.vz + pin;
			/* meeting it faster takes that much off the slide down */
			if ( speed > 50.f && p.s > 0.5f && p.c < k_turn_share * speed )
				up = std::max( up, std::min( p.c + std::min( acc * p.fr, 30.f ) * std::sqrtf( 1.f - p.c * p.c / ( speed * speed ) ), k_turn_share * speed ) );
			if ( p.z <= top + 1e-3f || vza >= 0.f )
				return up;
			const float f = ( p.z - top ) / ( -vza * dt );
			return std::min( up, f >= 1.f ? ( gap( p ) - 0.004f ) / dt : gap( p ) / ( std::max( f, 0.05f ) * dt ) );
		}
		void step( st_t& p, const float c ) const
		{
			const float vza = p.vz + pin;
			const float in  = c * nh - vza * nz;
			float vz1       = vza;
			float cl        = c;
			if ( in * dt > p.s + k_dist_eps ) {
				const float f = std::clamp( p.s / ( in * dt ), 0.f, 1.f );
				vz1           = vza + nz * in;
				cl            = c - nh * in;
				p.z += dt * ( f * vza + ( 1.f - f ) * vz1 );
				p.s = 0.f;
			} else {
				p.z += dt * vza;
				p.s = std::max( p.s - in * dt, 0.f );
			}
			/* CategorizePosition: rising at the end of the move = air friction 0.25 for the next press */
			p.fr = vz1 > 0.f ? 0.25f : 1.f;
			p.c  = cl;
			p.vz = vz1 + pin;
		}
		/* press that ends the clip level ( a hair under 0: the next press keeps full friction ) */
		float hold( const st_t& p ) const
		{
			const float lo = reach_lo( p ), hi = std::max( reach_hi( p ), lo );
			return std::clamp( ( -0.02f - ( p.vz + pin ) * ( 1.f - nz * nz ) ) / ( nh * nz ), lo, hi );
		}
		/* feet over the lip height with the hull over the top = lands there */
		bool lands( const st_t& p ) const { return p.z > top + 1e-3f && gap( p ) < -0.002f; }
		/* first press of the ride that stays highest: every press flown with level holds after it. end_z = where that leaves you */
		float pick( const st_t& p0, const int ticks, float* end_z = nullptr ) const
		{
			const float lo = reach_lo( p0 ), hi = std::max( reach_hi( p0 ), lo );
			const bool under = p0.z <= top - 0.02f;
			float best_c = hold( p0 ), best = -FLT_MAX;
			for ( int i = -1; i <= 24; ++i ) {
				const float c = i < 0 ? best_c : lo + ( hi - lo ) * static_cast< float >( i ) / 24.f;
				st_t p        = p0;
				step( p, c );
				if ( i >= 0 && under && p.z > top - 0.02f )
					continue;
				bool bad = !under && lands( p );
				for ( int t = 1; t < ticks && !bad; ++t ) {
					step( p, hold( p ) );
					bad = !under && lands( p );
				}
				const float score = bad ? -1e6f : std::min( p.z, top ) + 0.02f * std::min( p.vz - pin, 0.f );
				if ( score > best + 0.02f ) {
					best   = score;
					best_c = c;
				}
			}
			if ( end_z )
				*end_z = best;
			return best_c;
		}
	};

	/* the ride off the plane math, proven by 2 sims. false = not a plain slope here ( seam, end, prop edge ): the search below takes it */
	bool solve_plane_ride( sim_runner_t& runner, const c_user_cmd* live_cmd, const surf_surface_t& lip, const c_vector& tangent_in, const c_vector& mins,
	                       const c_vector& maxs, const float pin, const float raw_yaw,
	                       const float k_acc, const float max_spd, const bool auto_crouch, c_user_cmd& out_cmd, bool& out_pinned, float& out_end_vz,
	                       const float al_max = FLT_MAX )
	{
		const c_vector o0 = g_prediction.backup_data.m_origin;
		const c_vector v0 = g_prediction.backup_data.m_velocity;
		const bool duck0  = ( g_prediction.backup_data.m_flags & fl_ducking ) != 0;
		const float dt    = g_interfaces.m_global_vars_base->m_interval_per_tick;

		runner.restore( );

		/* the plane under the hull now, not the lip's: a slope can bend on the way down */
		constexpr float k_probe = 12.f;
		ls_filter_t filter( runner.local );
		trace_t tr{ };
		ray_t ray( o0, c_vector( o0.m_x - lip.n.m_x * k_probe, o0.m_y - lip.n.m_y * k_probe, o0.m_z - lip.n.m_z * k_probe ), mins, maxs );
		g_interfaces.m_engine_trace->trace_ray( ray, mask_playersolid, &filter, &tr );
		const bool hit = !tr.m_start_solid && tr.m_fraction < 1.f && !botox_is_ladder_trace( tr ) && is_surf_normal( tr.m_plane.m_normal );
		/* feet still over the lip ( a lip pin, a tuck release ): the sweep passes the slope or meets the top, the lip says where the slope is */
		const bool above = lip.has_flat_top && o0.m_z > lip.top_z - 0.05f;
		surf_surface_t sf = lip;
		if ( hit && !above ) {
			sf.n    = tr.m_plane.m_normal;
			sf.n_xy = horiz_unit( sf.n );
		}
		if ( sf.n_xy.m_x * lip.n_xy.m_x + sf.n_xy.m_y * lip.n_xy.m_y < 0.85f )
			return false;
		c_vector tangent( -sf.n_xy.m_y, sf.n_xy.m_x, 0.f );
		if ( tangent.m_x * tangent_in.m_x + tangent.m_y * tangent_in.m_y < 0.f )
			tangent = tangent * -1.f;

		const float fr = std::max( runner.local->get_surface_friction( ), 0.01f );
		slope_t m;
		m.nz  = sf.n.m_z;
		m.nh  = std::sqrtf( 1.f - m.nz * m.nz );
		m.top = sf.has_flat_top ? sf.top_z : FLT_MAX;
		m.pin = pin;
		m.dt  = dt;
		slope_t::st_t p0;
		p0.s  = hit && !above ? tr.m_fraction * k_probe * ( lip.n.m_x * sf.n.m_x + lip.n.m_y * sf.n.m_y + lip.n.m_z * sf.n.m_z )
		                      : lip_gap( lip, o0, mins, maxs ) * m.nh + ( o0.m_z - lip.top_z - k_dist_eps ) * m.nz;
		if ( p0.s < -0.5f )
			return false;
		p0.s = std::max( p0.s, 0.f );
		p0.c  = closing_vel( sf, v0 );
		p0.vz = v0.m_z;
		p0.z  = o0.m_z;
		p0.fr = fr;

		m.speed         = v0.length_2d( );
		const int ticks = static_cast< int >( 0.375f / dt );
		const auto acc  = [ & ]( const bool d ) { return k_acc / fr * max_spd * ( d ? k_duck_crop : 1.f ); };
		bool duck       = duck0;
		float end_z     = 0.f;
		m.acc           = acc( duck );
		float want      = m.pick( p0, ticks, &end_z );
		/* ducked press is x 0.34 = slides down: stand up once the standing feet ( -9 ) clear the slope and that still ends higher */
		if ( duck0 && auto_crouch && p0.s > 9.f * m.nz + 0.05f ) {
			slope_t::st_t up = p0;
			up.s -= 9.f * m.nz;
			up.z -= 9.f;
			float up_z = 0.f;
			m.acc      = acc( false );
			if ( const float c = m.pick( up, ticks, &up_z ); up_z > end_z ) {
				duck = false;
				want = c;
				p0   = up;
			} else
				m.acc = acc( true );
		}

		/* braking or slow: stay level. a climb ends rising = friction 0.25 on the next press = every other tick brakes nothing, and its press
		   takes the whole 30 u/s air cap = no speed along from a stand */
		if ( const float al = v0.m_x * tangent.m_x + v0.m_y * tangent.m_y; al > al_max || al < 100.f )
			want = std::min( want, m.hold( p0 ) );

		/* beside the slope, not on it: only steer in when the press gets there and the slope is still there at that spot */
		if ( !hit && !above ) {
			slope_t::st_t p = p0;
			m.step( p, want );
			float in = want;
			int t    = 1;
			for ( ; t < 2 * ticks && p.s > 0.f; ++t ) {
				const float c = m.hold( p );
				in += c;
				m.step( p, c );
			}
			if ( p.s > 0.f )
				return false;
			const float along = ( v0.m_x * tangent.m_x + v0.m_y * tangent.m_y ) * dt * static_cast< float >( t );
			const c_vector at( o0.m_x - sf.n_xy.m_x * in * dt + tangent.m_x * along, o0.m_y - sf.n_xy.m_y * in * dt + tangent.m_y * along, p.z );
			trace_t there{ };
			ray_t meet( c_vector( at.m_x + sf.n.m_x * 6.f, at.m_y + sf.n.m_y * 6.f, at.m_z + sf.n.m_z * 6.f ),
			            c_vector( at.m_x - sf.n.m_x * 6.f, at.m_y - sf.n.m_y * 6.f, at.m_z - sf.n.m_z * 6.f ), mins, maxs );
			g_interfaces.m_engine_trace->trace_ray( meet, mask_playersolid, &filter, &there );
			if ( there.m_start_solid || there.m_fraction >= 1.f || !is_surf_normal( there.m_plane.m_normal ) )
				return false;
		}

		/* prove it: the sim ends where the math says, and the tick after still has an airborne hold */
		const auto fly = [ & ]( const float c_target, const slope_t::st_t& from, const c_vector& v, const bool d, const int tick, c_user_cmd& probe ) {
			float yaw = 0.f, wish = 0.f;
			if ( al_max == FLT_MAX || !brake_move( sf, tangent, v, c_target, al_max, d, k_acc / fr * from.fr, max_spd, yaw, wish ) )
				closing_move( sf, tangent, v, c_target, d, k_acc / fr * from.fr, max_spd, yaw, wish );
			probe                  = *live_cmd;
			probe.m_view_point.m_y = raw_yaw;
			set_world_move( &probe, yaw, wish, d );
			runner.step( probe, tick, true );
			return !( runner.local->get_flags( ) & fl_onground ) && runner.local->get_move_type( ) == e_move_types::move_type_walk;
		};
		for ( const float share : { 1.f, 0.6f, 0.f } ) {
			const float c   = p0.c + ( want - p0.c ) * share;
			slope_t::st_t p = p0;
			m.step( p, c );
			c_user_cmd probe, next;
			runner.restore( );
			if ( !fly( c, p0, v0, duck, 0, probe ) )
				continue;
			const c_vector o1 = runner.local->get_abs_origin( );
			const c_vector v1 = runner.local->get_velocity( );
			if ( ( ( runner.local->get_flags( ) & fl_ducking ) != 0 ) != duck || o1.m_z < p.z - 0.15f || v1.m_z < p.vz - 2.f ||
			     ( v1.length_2d( ) == 0.f && v0.length_2d( ) > 0.f ) )
				continue;
			p.z  = o1.m_z;
			p.vz = v1.m_z;
			p.c  = closing_vel( sf, v1 );
			if ( !fly( m.hold( p ), p, v1, duck, 1, next ) )
				continue;
			runner.restore( );
			out_cmd    = probe;
			out_end_vz = v1.m_z;
			out_pinned = v1.m_z >= pin - 6.f && v1.m_z <= 35.f && o1.m_z <= lip.top_z + 0.65f && o1.m_z >= o0.m_z - 0.3f;
			return true;
		}
		runner.restore( );
		return false;
	}

	template < typename RestoreFn >
	bool find_lip_pin( sim_runner_t& runner, const c_user_cmd* live_cmd, const surf_surface_t& sf, const c_vector& tangent,
	                   const c_vector& mins, const c_vector& maxs, const float pin, const float raw_yaw, const float k_acc,
	                   const float max_spd, const bool duck, const RestoreFn& restore_fn, const int tick_offset,
	                   int& sims_used, const int sim_cap, const n_tick::c_sim_budget& budget, bool& out_exact_pin, c_user_cmd& out_cmd, float& out_vz )
	{
		out_exact_pin = false;
		restore_fn( );
		const c_vector s_v  = runner.local->get_velocity( );
		const float c0      = closing_vel( sf, s_v );
		const float vxy0    = s_v.length_2d( );
		const c_vector s_o  = runner.local->get_origin( );
		const float a       = k_acc * max_spd * ( duck ? k_duck_crop : 1.f );
		const float lim_lo  = c0 - a;
		const float lim_hi  = std::max( c0, std::min( c0 + a, 30.f ) );
		const float dt      = g_interfaces.m_global_vars_base->m_interval_per_tick;

		bool has_best_air       = false;
		float best_air_score    = -FLT_MAX;
		float best_air_vz       = -FLT_MAX;
		c_user_cmd best_air_cmd = { };

		const auto verdict = [ & ]( const c_vector& ro, const c_vector& rv, const int fl, const int mt ) -> int {
			if ( mt != e_move_types::move_type_walk )
				return 2;
			if ( fl & fl_onground )
				return ( ro.m_z >= sf.top_z - 1.5f ) ? 2 : 0;
			if ( rv.m_z >= pin - 1.5f && rv.m_z <= 35.f && ro.m_z >= sf.top_z - 0.60f && ro.m_z <= sf.top_z + 0.65f &&
			     ( rv.m_x != 0.f || rv.m_y != 0.f || vxy0 == 0.f ) )
				return 1;
			if ( ro.m_z >= sf.top_z - 0.1f && lip_gap( sf, ro, mins, maxs ) < 0.f )
				return 2;
			return 0;
		};

		const auto run_cmd = [ & ]( const float yaw, const float wish, c_user_cmd& probe, int& out_v, float& out_rvz ) -> bool {
			if ( sims_used >= sim_cap || budget.expired( ) )
				return false;
			probe                  = *live_cmd;
			probe.m_view_point.m_y = raw_yaw;
			set_world_move( &probe, yaw, wish, duck );
			restore_fn( );
			runner.step( probe, tick_offset, true );
			++sims_used;
			const int fl      = runner.local->get_flags( );
			const int mt      = runner.local->get_move_type( );
			const c_vector ro = runner.local->get_abs_origin( );
			const c_vector rv = runner.local->get_velocity( );
			out_rvz           = rv.m_z;
			out_v             = verdict( ro, rv, fl, mt );
			if ( !( fl & fl_onground ) && mt == e_move_types::move_type_walk ) {
				const float ro_gap     = lip_gap( sf, ro, mins, maxs );
				const bool changed_dk  = ( ( fl & fl_ducking ) != 0 ) != ( ( g_prediction.backup_data.m_flags & fl_ducking ) != 0 );
				const float gap_bonus  = ( ro_gap >= 0.f ) ? 100.f : ( changed_dk ? -100.f : -20.f );
				const float sc         = gap_bonus + ro.m_z * 3.f + rv.m_z * 0.15f;
				if ( !has_best_air || sc > best_air_score ) {
					has_best_air   = true;
					best_air_score = sc;
					best_air_vz    = rv.m_z;
					best_air_cmd   = probe;
				}
			}
			return true;
		};

		const auto finish_pin = [ & ]( const float c_pin, const c_user_cmd& base_probe, const float base_vz ) -> bool {
			const c_vector base_v = runner.local->get_velocity( );
			const float base_speed = base_v.m_x * tangent.m_x + base_v.m_y * tangent.m_y;
			out_exact_pin = true;
			out_cmd       = base_probe;
			out_vz        = base_vz;
			if ( sims_used < sim_cap ) {
				float ws_yaw = 0.f, ws_wish = 0.f;
				if ( make_wallstrafe_move( sf, tangent, s_v, c_pin, duck, k_acc, max_spd, ws_yaw, ws_wish ) ) {
					c_user_cmd ws_probe;
					int wv      = 0;
					float w_rvz = 0.f;
					if ( run_cmd( ws_yaw, ws_wish, ws_probe, wv, w_rvz ) && wv == 1 ) {
						const c_vector ws_v = runner.local->get_velocity( );
						if ( ws_v.m_x * tangent.m_x + ws_v.m_y * tangent.m_y > base_speed ) {
							out_cmd = ws_probe;
							out_vz  = w_rvz;
						}
					}
				}
			}
			return true;
		};

		/* 1. Try coast first */
		{
			c_user_cmd probe;
			int v     = 0;
			float rvz = 0.f;
			if ( !run_cmd( raw_yaw, 0.f, probe, v, rvz ) )
				return false;
			if ( v == 1 )
				return finish_pin( c0, probe, rvz );
		}

		/* 2. Bracket + bisect closing velocity on the lip */
		const float cs = std::clamp( lip_gap( sf, s_o, mins, maxs ) / dt, lim_lo, lim_hi );
		const auto run_c = [ & ]( const float c, c_user_cmd& probe, float& rvz ) -> int {
			float y = 0.f, w = 0.f;
			press_closing( sf, c0, c, duck, k_acc, y, w );
			int v = 0;
			if ( !run_cmd( y, w, probe, v, rvz ) )
				return -1;
			return v;
		};

		c_user_cmd probe;
		float rvz    = 0.f;
		const int k0 = run_c( cs, probe, rvz );
		if ( k0 < 0 )
			goto fallback_air;
		if ( k0 == 1 )
			return finish_pin( cs, probe, rvz );

		{
			float lo = cs, hi = cs, step = 1e-4f / dt;
			bool bracket = false, dead = false;
			for ( int i = 0; i < 14 && !bracket && !dead && sims_used < sim_cap; ++i, step *= 2.f ) {
				const float c = ( k0 == 0 ) ? std::min( lo + step, lim_hi ) : std::max( hi - step, lim_lo );
				const int r   = run_c( c, probe, rvz );
				if ( r < 0 )
					goto fallback_air;
				if ( r == 1 )
					return finish_pin( c, probe, rvz );
				if ( k0 == 0 ) {
					if ( r == 2 ) {
						hi      = c;
						bracket = true;
					} else if ( c >= lim_hi ) {
						dead = true;
					} else {
						lo = c;
					}
				} else {
					if ( r == 0 ) {
						lo      = c;
						bracket = true;
					} else if ( c <= lim_lo ) {
						dead = true;
					} else {
						hi = c;
					}
				}
			}

			for ( int i = 0; bracket && i < 16 && ( hi - lo ) > 1e-3f && sims_used < sim_cap; ++i ) {
				const float mid = 0.5f * ( lo + hi );
				if ( !( mid > lo && mid < hi ) )
					break;
				const int r = run_c( mid, probe, rvz );
				if ( r < 0 )
					goto fallback_air;
				if ( r == 1 )
					return finish_pin( mid, probe, rvz );
				if ( r == 0 )
					lo = mid;
				else
					hi = mid;
			}
		}

	fallback_air:
		if ( tick_offset == 0 && s_o.m_z <= sf.top_z + 4.f && sims_used + 2 <= sim_cap ) {
			const float tang_yaw   = rad2deg( std::atan2f( tangent.m_y, tangent.m_x ) );
			const float into_cross = tangent.m_x * ( -sf.n_xy.m_y ) - tangent.m_y * ( -sf.n_xy.m_x );
			const float into_sign  = ( into_cross >= 0.f ) ? 1.f : -1.f;
			for ( const float ang : { 96.f, 105.f } ) {
				c_user_cmd lprobe;
				int lv     = 0;
				float lrvz = 0.f;
				if ( run_cmd( std::remainderf( tang_yaw + into_sign * ang, 360.f ), k_wish_max, lprobe, lv, lrvz ) && lv == 1 )
					return finish_pin( closing_vel( sf, s_v ), lprobe, lrvz );
			}
		}

		if ( tick_offset == 0 && has_best_air ) {
			out_exact_pin = false;
			out_cmd       = best_air_cmd;
			out_vz        = best_air_vz;
			return true;
		}

		return false;
	}

	bool solve_lip_catch( sim_runner_t& runner, const c_user_cmd* live_cmd, const surf_surface_t& sf, const c_vector& tangent,
	                      const c_vector& mins, const c_vector& maxs, const float pin, const float raw_yaw, const float k_acc,
	                      const float max_spd, const bool auto_crouch, const int k_cross, const float zc,
	                      c_user_cmd& out_cmd, bool& out_pinned, float& out_end_vz )
	{
		n_tick::c_sim_budget budget;
		budget.start( 0.50f, 0.f, n_tick::search_ls, 1.f, true );

		const c_vector o0 = g_prediction.backup_data.m_origin;
		const c_vector v0 = g_prediction.backup_data.m_velocity;
		const bool duck0  = ( g_prediction.backup_data.m_flags & fl_ducking ) != 0;
		const float dt    = g_interfaces.m_global_vars_base->m_interval_per_tick;

		int sims_used         = 0;
		constexpr int sim_cap = 60;

		/* Execute a previously proven arrival pin regardless of ducked/standing k_cross (handles both k_cross==0 and ks==0 unduck-pin). */
		if ( s_next_pin.cmd == live_cmd->m_command_number ) {
			c_user_cmd probe       = *live_cmd;
			probe.m_view_point.m_y = raw_yaw;
			set_world_move( &probe, s_next_pin.yaw, s_next_pin.wish, s_next_pin.duck );
			runner.restore( );
			runner.step( probe, 0, true );
			const int fl      = runner.local->get_flags( );
			const int mt      = runner.local->get_move_type( );
			const c_vector ro = runner.local->get_abs_origin( );
			const c_vector rv = runner.local->get_velocity( );
			if ( !( fl & fl_onground ) && mt == e_move_types::move_type_walk && rv.m_z >= pin - 1.5f && rv.m_z <= 35.f &&
			     ( rv.length_2d( ) > 0.f || v0.length_2d( ) == 0.f ) &&
			     ro.m_z >= sf.top_z - 0.60f && ro.m_z <= sf.top_z + ( s_next_pin.duck ? 0.65f : 2.1f ) ) {
				clear_pin_plan( );
				out_cmd    = probe;
				out_pinned = rv.m_z >= pin - 12.f;
				out_end_vz = rv.m_z;
				runner.restore( );
				return true;
			}
		}
		clear_pin_plan( );

		if ( k_cross < 0 ) {
			runner.restore( );
			return false;
		}

		/* feet height half a second after meeting the slope at its lip with this fall speed */
		const auto height_after = [ & ]( const float vz, const float acc ) {
			slope_t m;
			m.nz  = sf.n.m_z;
			m.nh  = std::sqrtf( 1.f - m.nz * m.nz );
			m.top = sf.top_z;
			m.pin = pin;
			m.dt  = dt;
			m.acc = acc;
			slope_t::st_t p;
			p.vz = vz;
			p.z  = sf.top_z;
			for ( int t = static_cast< int >( 0.5f / dt ); t > 0; --t )
				m.step( p, m.hold( p ) );
			return p.z;
		};

		/* standing feet START the crossing within 2u over the top: the 2u ground probe lands a hull that is over the lip. tuck ( feet + 9 ) the
		   tick before, stand up on the crossing tick: the stand up's own ground check stops the whole fall, that tick's walk carries the hull
		   out past the lip = airborne on the pin vz, feet up to 2u over the top. costs speed over 250 only */
		const auto try_tuck_release = [ & ]( ) -> bool {
			if ( !auto_crouch || !sf.has_flat_top || ( !duck0 && k_cross != 1 ) )
				return false;
			runner.restore( );
			const float st0 = runner.local->get_stamina( );
			int ks          = -1;
			float fs = 0.f, zs = 0.f;
			const float standing_z = o0.m_z - ( duck0 ? 9.f : 0.f );
			if ( !crossing_ticks( sf.top_z, standing_z, v0.m_z, 36.f, pin, dt, ks, fs, &zs ) ||
			     ( zs - sf.top_z ) <= 0.02f || ( zs - sf.top_z ) > 2.05f || ks > 1 )
				return false;

			/* a tick's press moves the hull by a * dt^2 */
			const float reach       = ( 64.f * dt ) * ( 64.f * dt );
			const float entry_speed = v0.m_x * tangent.m_x + v0.m_y * tangent.m_y;
			const float good_speed  = std::min( entry_speed, 250.f ) - 1.f;
			/* faster than 250 and a soft landing: the bare slope keeps the speed and barely sinks */
			if ( entry_speed > 265.f && height_after( v0.m_z + 2.f * pin * static_cast< float >( ks ), k_acc * max_spd ) > sf.top_z - k_soft_sink )
				return false;
			float best_speed        = -FLT_MAX;
			float best_yaw = 0.f, best_wish = 0.f, best_vz = 0.f;
			/* the stand up tick off the current START ( restore_fn ): true = airborne past the lip on the pin */
			const auto release = [ & ]( const auto& restore_fn, const int tick, const float p_yaw, const float p_wish ) {
				if ( sims_used >= sim_cap || budget.expired( ) )
					return;
				c_user_cmd probe       = *live_cmd;
				probe.m_view_point.m_y = raw_yaw;
				set_world_move( &probe, p_yaw, p_wish, false );
				restore_fn( );
				runner.step( probe, tick, true );
				++sims_used;
				const int fl     = runner.local->get_flags( );
				const c_vector o = runner.local->get_abs_origin( );
				const c_vector v = runner.local->get_velocity( );
				if ( ( fl & ( fl_onground | fl_ducking ) ) || runner.local->get_move_type( ) != e_move_types::move_type_walk || v.m_z < pin - 1.5f ||
				     v.m_z > 15.f || o.m_z < sf.top_z - 0.5f || o.m_z > sf.top_z + 2.1f || !( v.length_2d( ) > 0.f || v0.length_2d( ) == 0.f ) ||
				     runner.local->get_stamina( ) > st0 + 1.f )
					return;
				const float speed = v.m_x * tangent.m_x + v.m_y * tangent.m_y;
				if ( speed <= best_speed )
					return;
				best_speed = speed;
				best_yaw   = p_yaw;
				best_wish  = p_wish;
				best_vz    = v.m_z;
			};
			const auto search = [ & ]( const auto& restore_fn, const int tick, const c_vector& v, const float gap ) {
				for ( const float exit_gap : { 0.03f, 0.08f, 0.15f } ) {
					float yaw = 0.f, wish = 0.f;
					make_wallstrafe_move( sf, tangent, v, ( gap - exit_gap * reach ) / dt, false, k_acc, max_spd, yaw, wish );
					release( restore_fn, tick, yaw, wish );
					if ( best_speed >= good_speed )
						return;
				}
				/* grounded for the tick = friction: more along keeps the speed, as long as the walk still clears the lip */
				for ( const float angle : { 62.f, 54.f, 46.f, 38.f, 30.f, 22.f, 14.f, 8.f } ) {
					const float prev = best_speed;
					const float a    = deg2rad( angle );
					release( restore_fn, tick,
					         rad2deg( std::atan2f( tangent.m_y * std::cosf( a ) + sf.n_xy.m_y * std::sinf( a ), tangent.m_x * std::cosf( a ) + sf.n_xy.m_x * std::sinf( a ) ) ),
					         k_wish_max );
					if ( best_speed >= good_speed || ( prev > -FLT_MAX && best_speed == prev ) )
						return;
				}
			};

			const float g0 = lip_gap( sf, o0, mins, maxs );
			if ( ks == 0 ) {
				if ( g0 > 0.05f )
					return false;
				search( [ & ] { runner.restore( ); }, 0, v0, g0 );
				runner.restore( );
				if ( best_speed == -FLT_MAX )
					return false;
				out_cmd                = *live_cmd;
				out_cmd.m_view_point.m_y = raw_yaw;
				set_world_move( &out_cmd, best_yaw, best_wish, false );
				out_pinned = true;
				out_end_vz = best_vz;
				return true;
			}

			float sent_speed = -FLT_MAX;
			for ( const float at : { -0.03f, -0.10f, -0.22f, -0.40f } ) {
				const float gt = at * reach;
				if ( sims_used >= sim_cap - 4 || budget.expired( ) )
					break;
				float p1_yaw = 0.f, p1_wish = 0.f;
				make_wallstrafe_move( sf, tangent, v0, ( g0 - gt ) / dt, true, k_acc, max_spd, p1_yaw, p1_wish );
				c_user_cmd p1       = *live_cmd;
				p1.m_view_point.m_y = raw_yaw;
				set_world_move( &p1, p1_yaw, p1_wish, true );
				runner.restore( );
				runner.step( p1, 0, true );
				++sims_used;
				const int fl1 = runner.local->get_flags( );
				if ( ( fl1 & fl_onground ) || runner.local->get_move_type( ) != e_move_types::move_type_walk || !( fl1 & fl_ducking ) )
					continue;
				const float gap1   = lip_gap( sf, runner.local->get_abs_origin( ), mins, maxs );
				const c_vector v1  = runner.local->get_velocity( );
				const float bounds = runner.bounds;
				if ( gap1 >= 0.f || !g_prediction.snapshot_save( 0 ) )
					continue;
				best_speed = -FLT_MAX;
				search(
				    [ & ] {
					    runner.restore( );
					    g_prediction.snapshot_load( 0 );
					    runner.bounds = bounds;
				    },
				    1, v1, gap1 );
				if ( best_speed <= sent_speed )
					continue;
				sent_speed      = best_speed;
				s_next_pin.cmd  = live_cmd->m_command_number + 1;
				s_next_pin.yaw  = best_yaw;
				s_next_pin.wish = best_wish;
				s_next_pin.duck = false;
				out_cmd         = p1;
				out_pinned      = false;
				out_end_vz      = v1.m_z;
				if ( sent_speed >= good_speed )
					break;
			}
			runner.restore( );
			return sent_speed > -FLT_MAX;
		};

		/* k_cross == 0: bisect/keep airborne on the crossing tick first. */
		if ( k_cross == 0 ) {
			const auto root_restore = [ & ] { runner.restore( ); };
			// A simulated miss can still return a usable airborne fallback. Keep it
			// in reserve while looking for an actual catch in the other stance.
			bool have_air = false;
			const auto try_stance = [ & ]( bool duck ) {
				c_user_cmd candidate = *live_cmd;
				float vz = 0.f;
				bool exact = false;
				if ( !find_lip_pin( runner, live_cmd, sf, tangent, mins, maxs, pin, raw_yaw, k_acc, max_spd, duck,
				                    root_restore, 0, sims_used, sim_cap, budget, exact, candidate, vz ) )
					return false;
				if ( exact || !have_air ) {
					out_cmd = candidate;
					out_end_vz = vz;
					out_pinned = exact && vz >= pin - 12.f;
					have_air = true;
				}
				return exact;
			};
			if ( !try_stance( duck0 ) && auto_crouch && !budget.expired( ) ) {
				if ( try_tuck_release( ) )
					return true;
				try_stance( !duck0 );
			}
			runner.restore( );
			if ( out_pinned )
				return true;
			/* no pin: the search's best miss can still be half a lip clip, else the slope math knows better */
			c_user_cmd ride = *live_cmd;
			bool ride_pin   = false;
			float ride_vz   = 0.f;
			if ( solve_plane_ride( runner, live_cmd, sf, tangent, mins, maxs, pin, raw_yaw, k_acc, max_spd, auto_crouch, ride, ride_pin, ride_vz ) &&
			     ( !have_air || ride_vz > out_end_vz - 5.f ) ) {
				out_cmd    = ride;
				out_pinned = ride_pin;
				out_end_vz = ride_vz;
				return true;
			}
			return have_air;
		}

		/* k_cross == 1: arrive at proven lip gap this tick so tick+1 catches an airborne edge-pin. */
		if ( k_cross == 1 ) {
			const float g0 = lip_gap( sf, o0, mins, maxs );
			const float c0 = closing_vel( sf, v0 );
			const float ot = ( 64.f * dt ) * ( 64.f * dt );

			const auto try_arrive_stance = [ & ]( const bool try_duck ) -> bool {
				float gts[ 32 ]{ };
				int ng = 0;
				if ( sf.has_flat_top ) {
					for ( const float o : { -0.02f, -0.05f, -0.12f, -0.25f, -0.40f } )
						gts[ ng++ ] = o * ot;
					if ( ot < 1.f ) {
						for ( const float o : { -0.02f, -0.05f, -0.12f, -0.25f } )
							gts[ ng++ ] = o;
					}
				}
				for ( const float o : { 0.0002f, 0.0006f, 0.0015f, 0.003f, 0.006f, 0.012f, 0.025f, 0.05f, 0.12f, 0.25f, 0.50f, 1.0f } )
					gts[ ng++ ] = o;

				for ( int i = 0; i < ng && sims_used < sim_cap - 4 && !budget.expired( ); ++i ) {
					const float gt      = gts[ i ];
					const float want_cl = ( g0 - gt ) / dt;
					float p1_yaw = 0.f, p1_wish = 0.f;
					press_closing( sf, c0, want_cl, try_duck, k_acc, p1_yaw, p1_wish );

					c_user_cmd p1       = *live_cmd;
					p1.m_view_point.m_y = raw_yaw;
					set_world_move( &p1, p1_yaw, p1_wish, try_duck );

					runner.restore( );
					runner.step( p1, 0, true );
					++sims_used;

					const int fl1     = runner.local->get_flags( );
					const int mt1     = runner.local->get_move_type( );
					const c_vector o1 = runner.local->get_abs_origin( );
					if ( ( fl1 & fl_onground ) || mt1 != e_move_types::move_type_walk || ( ( fl1 & fl_ducking ) != 0 ) != try_duck )
						continue;
					if ( o1.m_z <= sf.top_z + 0.01f )
						continue;

					if ( !g_prediction.snapshot_save( 0 ) )
						continue;
					const float saved_bounds = runner.bounds;
					const bool s_duck        = ( fl1 & fl_ducking ) != 0;

					const auto snap_restore = [ & ] {
						runner.restore( );
						g_prediction.snapshot_load( 0 );
						runner.bounds = saved_bounds;
					};

					c_user_cmd p2;
					float p2_vz   = 0.f;
					bool p2_exact = false;
					if ( find_lip_pin( runner, live_cmd, sf, tangent, mins, maxs, pin, raw_yaw, k_acc, max_spd, s_duck,
					                   snap_restore, 1, sims_used, sim_cap, budget, p2_exact, p2, p2_vz ) &&
					     p2_exact ) {
						const float wp_r  = deg2rad( p2.m_view_point.m_y );
						const float wx    = p2.m_forward_move * std::cosf( wp_r ) + p2.m_side_move * std::sinf( wp_r );
						const float wy    = p2.m_forward_move * std::sinf( wp_r ) - p2.m_side_move * std::cosf( wp_r );
						const float w_len = std::hypot( wx, wy );

						s_next_pin.cmd  = live_cmd->m_command_number + 1;
						s_next_pin.yaw  = ( w_len > 1e-4f ) ? rad2deg( std::atan2f( wy, wx ) ) : raw_yaw;
						s_next_pin.wish = std::min( w_len, k_wish_max );
						s_next_pin.duck = ( p2.m_buttons & in_duck ) != 0;

						out_cmd    = p1;
						out_pinned = false;
						out_end_vz = runner.local->get_velocity( ).m_z;
						runner.restore( );
						return true;
					}
				}
				return false;
			};

			// The first stance can exhaust the search before the unduck window.
			if ( try_tuck_release( ) )
				return true;
			if ( try_arrive_stance( duck0 ) )
				return true;
			if ( auto_crouch && !budget.expired( ) && try_arrive_stance( !duck0 ) )
				return true;

			if ( solve_plane_ride( runner, live_cmd, sf, tangent, mins, maxs, pin, raw_yaw, k_acc, max_spd, auto_crouch, out_cmd, out_pinned, out_end_vz ) )
				return true;

			/* Neither stance caught an exact 2-tick pin yet: steer just outside the hull-calibrated lip (gt_safe = 0.08)
			   so we stay airborne into k_cross == 0 instead of landing on the flat top. */
			{
				const float want_safe = ( g0 - 0.08f ) / dt;
				const float auth0     = k_acc * max_spd * ( duck0 ? k_duck_crop : 1.f );
				const float cl_lim_lo = c0 - auth0;
				const float cl_lim_hi = std::max( c0, std::min( c0 + auth0, 30.f ) );
				const float cl_s      = std::clamp( want_safe, cl_lim_lo, cl_lim_hi );

				float sy = 0.f, sw = 0.f;
				make_wallstrafe_move( sf, tangent, v0, cl_s, duck0, k_acc, max_spd, sy, sw );
				c_user_cmd sp       = *live_cmd;
				sp.m_view_point.m_y = raw_yaw;
				set_world_move( &sp, sy, sw, duck0 );
				runner.restore( );
				runner.step( sp, 0, true );
				if ( !( runner.local->get_flags( ) & fl_onground ) && runner.local->get_move_type( ) == e_move_types::move_type_walk ) {
					out_cmd    = sp;
					out_pinned = false;
					out_end_vz = runner.local->get_velocity( ).m_z;
					runner.restore( );
					return true;
				}

				press_closing( sf, c0, cl_s, duck0, k_acc, sy, sw );
				set_world_move( &sp, sy, sw, duck0 );
				runner.restore( );
				runner.step( sp, 0, true );
				if ( !( runner.local->get_flags( ) & fl_onground ) && runner.local->get_move_type( ) == e_move_types::move_type_walk ) {
					out_cmd    = sp;
					out_pinned = false;
					out_end_vz = runner.local->get_velocity( ).m_z;
					runner.restore( );
					return true;
				}
			}
		}

		/* k_cross >= 2: if already ducked and standing crossing is at ks<=1 dead-phase, try silent unduck-pin before continuing guide. */
		if ( k_cross >= 2 && try_tuck_release( ) )
			return true;

		/* k_cross >= 2: guide onto the lip standoff. standing when that stance still gets there: ducked air wish is x 0.34 = slides off a steep slope */
		const float g   = lip_gap( sf, o0, mins, maxs );
		const float c0  = closing_vel( sf, v0 );
		const float vxy = v0.length_2d( );
		const float hs  = 0.02f;

		runner.restore( );
		const float fr0 = std::clamp( runner.local->get_surface_friction( ), 0.01f, 1.f );

		struct plan_t {
			bool duck = false, ok = false;
			int k = -1;
			float f0 = 0.f, vz = 0.f, auth = 0.f;
			ls_guide_t gd;
		};
		const auto plan_for = [ & ]( const bool d ) {
			plan_t pl;
			pl.duck = d;
			pl.auth = k_acc * max_spd * ( d ? k_duck_crop : 1.f );
			if ( !crossing_ticks( sf.top_z, o0.m_z + ( d == duck0 ? 0.f : d ? 9.f : -9.f ), v0.m_z, d ? 27.f : 36.f, pin, dt, pl.k, pl.f0 ) || pl.k < 1 )
				return pl;
			pl.vz = v0.m_z + 2.f * pin * static_cast< float >( pl.k );
			/* rising = air friction 0.25: that press is only these ticks' when most of the fall is still ahead */
			if ( static_cast< float >( pl.k ) > std::max( v0.m_z, 0.f ) / -pin )
				pl.auth /= fr0;
			pl.gd = g > 0.f ? ls_guide( g - hs, g, -hs, c0, vxy, pl.k, pl.auth, 15.f, 256.f, true, dt )
			                : ls_guide( hs - g, 0.f, -1e9f, -c0, vxy, pl.k, pl.auth, 15.f, 256.f, true, dt );
			if ( g <= 0.f )
				pl.gd.v = -pl.gd.v;
			if ( g > 0.f && pl.gd.act == 'F' )
				pl.gd = ls_late( g - hs, c0, vxy, pl.k, pl.auth, 15.f, dt );
			/* one press from the lip needs no stop profile */
			pl.ok = pl.gd.act != 'F' || ( std::fabsf( g - hs ) < 0.7f * pl.auth * dt && std::fabsf( c0 ) < pl.auth );
			return pl;
		};

		plan_t pl = plan_for( duck0 );
		float land_c = FLT_MAX; /* set = skip the lip, come down on the slope right under it at this closing */
		if ( auto_crouch ) {
			const plan_t stand = plan_for( false );
			if ( stand.ok )
				pl = stand;
			else {
				/* too late for the lip standing up. under it: the most closing whose full brake still crosses the lip height outside it */
				const auto outside = [ & ]( float c ) {
					float gg = g, z = o0.m_z - ( duck0 ? 9.f : 0.f ), vz = v0.m_z;
					for ( int i = 0; i <= stand.k; ++i ) {
						const float z1 = z + ( vz + pin ) * dt;
						if ( z1 <= sf.top_z )
							return gg - c * dt * std::clamp( ( z - sf.top_z ) / std::max( z - z1, 1e-4f ), 0.f, 1.f ) > 0.01f;
						gg -= c * dt;
						/* the 2u ground probe already lands a hull over the top */
						if ( vz < 0.f && z1 <= sf.top_z + 2.05f && gg < 0.01f )
							return false;
						z = z1;
						vz += 2.f * pin;
						c = std::max( c - stand.auth, std::min( c, -30.f ) );
					}
					return gg > 0.01f;
				};
				/* past 30 the travel turns in ( turn_closing ) */
				float lo = std::max( c0 - stand.auth, std::min( c0, -30.f ) );
				float hi = vxy > 50.f ? std::min( c0 + std::min( stand.auth, 30.f ), std::max( c0, 0.7f * vxy ) ) : std::max( c0, std::min( c0 + stand.auth, 30.f ) );
				const bool lands = stand.k >= 1 && outside( lo );
				for ( int i = outside( hi ) ? ( lo = hi, 16 ) : 0; lands && i < 16; ++i ) {
					const float mid = 0.5f * ( lo + hi );
					( outside( mid ) ? lo : hi ) = mid;
				}
				/* or the ducked lip pin ( + 9u of air ): which one leaves you higher half a second on */
				const plan_t low = plan_for( true );
				if ( lands && ( !low.ok || height_after( stand.vz, stand.auth ) >= height_after( pin, low.auth ) ) ) {
					pl     = stand;
					land_c = lo;
				} else if ( low.ok )
					pl = low;
				else if ( stand.k >= 2 )
					pl = stand;
			}
		}
		const bool duck    = pl.duck;
		const int k_plan   = pl.k >= 1 ? pl.k : k_cross;
		const float auth   = k_acc * max_spd * ( duck ? k_duck_crop : 1.f );
		const float lim_lo = c0 - auth;
		const float lim_hi = std::max( c0, std::min( c0 + auth, 30.f ) );

		/* Reachability guard: never align in empty air when the lip cannot be reached during this fall. */
		const float max_lat = std::max( 30.f, std::min( vxy, std::fabsf( c0 ) + 30.f * static_cast< float >( k_plan ) ) );
		if ( g > max_lat * static_cast< float >( k_plan ) * dt + 24.f ) {
			runner.restore( );
			return false;
		}

		const ls_guide_t gd = pl.gd;
		float yaw = 0.f, wish = 0.f;
		float want_cl         = c0;
		const float time_left = std::max( 1, k_plan - 1 ) * dt;
		const float need_cl   = ( g - hs ) / time_left;

		// Once lined up, use the spare approach ticks for alternating strafes.
		// Leave enough authority to return to the same gap on the next tick.
		const float along = v0.m_x * tangent.m_x + v0.m_y * tangent.m_y;
		// Reversing +/-15 gives a 30 u/s delta, the peak of AirAccelerate's
		// speed gain. Leave a small margin if acceleration is the limit.
		const float swing = std::min( 15.f, 0.495f * auth );
		const bool accelerate = k_plan >= 5 && duck == duck0 && along > 30.f && swing > 1.f &&
		                        std::fabsf( g - hs ) <= 0.002f && std::fabsf( c0 ) <= swing + 0.1f;
		if ( land_c != FLT_MAX ) {
			want_cl = std::clamp( land_c, lim_lo, lim_hi );
			if ( land_c > lim_hi )
				turn_closing( sf, v0, land_c - c0, duck, k_acc, yaw, wish );
			else
				make_wallstrafe_move( sf, tangent, v0, want_cl, duck, k_acc, max_spd, yaw, wish );
		} else if ( accelerate ) {
			want_cl = -swing;
			make_wallstrafe_move( sf, tangent, v0, want_cl, duck, k_acc, max_spd, yaw, wish );
		} else if ( gd.act == 'D' ) {
			turn_closing( sf, v0, gd.v, duck, k_acc, yaw, wish );
			want_cl = std::clamp( c0 + gd.v, lim_lo, lim_hi );
		} else if ( gd.act == 'L' && gd.v > lim_hi ) {
			turn_closing( sf, v0, gd.v - c0, duck, k_acc, yaw, wish );
			want_cl = std::clamp( gd.v, lim_lo, lim_hi );
		} else if ( gd.act == 'F' && g > 0.f && need_cl > lim_hi && vxy > 50.f ) {
			turn_closing( sf, v0, std::min( 30.f, need_cl - c0 ), duck, k_acc, yaw, wish );
			want_cl = lim_hi;
		} else if ( gd.act == 'F' && g <= 0.f && need_cl < std::max( lim_lo, -30.f ) && vxy > 50.f ) {
			/* over the top, further than a press carries you out in time: turn out */
			turn_closing( sf, v0, std::max( -30.f, need_cl - c0 ), duck, k_acc, yaw, wish );
			want_cl = std::clamp( need_cl, lim_lo, lim_hi );
		} else {
			if ( gd.act != 'F' )
				want_cl = gd.v;
			else
				want_cl = need_cl;
			want_cl = std::clamp( want_cl, lim_lo, lim_hi );
			make_wallstrafe_move( sf, tangent, v0, want_cl, duck, k_acc, max_spd, yaw, wish );
		}

		c_user_cmd probe       = *live_cmd;
		probe.m_view_point.m_y = raw_yaw;
		set_world_move( &probe, yaw, wish, duck );
		runner.restore( );
		runner.step( probe, 0, true );

		const int fl1 = runner.local->get_flags( );
		const int mt1 = runner.local->get_move_type( );
		if ( !( fl1 & fl_onground ) && mt1 == e_move_types::move_type_walk ) {
			out_cmd    = probe;
			out_pinned = false;
			out_end_vz = runner.local->get_velocity( ).m_z;
			runner.restore( );
			return true;
		}

		/* that move lands: the bare press, then straight out ( a higher step right behind the lip ) */
		for ( const float c : { want_cl, std::max( c0 - auth, std::min( c0, -30.f ) ) } ) {
			press_closing( sf, c0, c, duck, k_acc, yaw, wish );
			probe                  = *live_cmd;
			probe.m_view_point.m_y = raw_yaw;
			set_world_move( &probe, yaw, wish, duck );
			runner.restore( );
			runner.step( probe, 0, true );
			if ( !( runner.local->get_flags( ) & fl_onground ) && runner.local->get_move_type( ) == e_move_types::move_type_walk ) {
				out_cmd    = probe;
				out_pinned = false;
				out_end_vz = runner.local->get_velocity( ).m_z;
				runner.restore( );
				return true;
			}
		}

		runner.restore( );
		return false;
	}

	/* the fall gets to the slope only after the feet pass its lip height: be where its face is at that moment, closing. off the line = the end of
	   the brush stops you dead, too far out = you land units lower and faster than needed */
	bool solve_entry( sim_runner_t& runner, const c_user_cmd* live_cmd, const surf_surface_t& sf, const c_vector& tangent, const c_vector& mins, const c_vector& maxs,
	                  const float grav, const float raw_yaw, const float k_acc, const float max_spd, c_user_cmd& out_cmd, float& out_end_vz )
	{
		const c_vector o0 = g_prediction.backup_data.m_origin;
		const c_vector v0 = g_prediction.backup_data.m_velocity;
		const bool duck   = ( g_prediction.backup_data.m_flags & fl_ducking ) != 0;
		const float dt    = g_interfaces.m_global_vars_base->m_interval_per_tick;
		const float nh    = std::sqrtf( 1.f - sf.n.m_z * sf.n.m_z );
		const float te    = sf.entry;
		const float down  = sf.top_z - ( o0.m_z + v0.m_z * te - 0.5f * grav * te * te );
		const float g_t   = down * sf.n.m_z / nh + 0.25f;
		const float g     = lip_gap( sf, o0, mins, maxs );
		const float c0    = closing_vel( sf, v0 );
		const float a     = k_acc * max_spd * ( duck ? k_duck_crop : 1.f );
		const float lo = c0 - a, hi = std::max( c0, std::min( c0 + a, 30.f ) );

		/* the last bit of the way in turns onto the face: the line to be on, seconds before the end */
		const float turn  = 0.8f * std::min( a, 30.f ) / dt;
		const float c_end = std::clamp( ( grav * te - v0.m_z ) * nh / sf.n.m_z, 20.f, std::max( k_turn_share * v0.length_2d( ), 20.f ) );
		const auto line_c = [ & ]( const float left ) { return std::max( c_end - turn * std::max( left, 0.f ), 0.f ); };
		const auto line_g = [ & ]( const float left ) {
			const float t = std::min( left, c_end / turn );
			return g_t + c_end * t - 0.5f * turn * t * t;
		};
		const float c = line_c( te - dt ) + ls_profile_step( g - line_g( te ), c0 - line_c( te ), 0.75f * a, a, dt );
		float yaw = 0.f, wish = 0.f;
		if ( const float need = ( g - line_g( te ) ) / std::max( te, dt ); c <= hi && std::fabsf( need ) > 30.f )
			turn_closing( sf, v0, std::clamp( need - c0, -30.f, 30.f ), duck, k_acc, yaw, wish );
		else
			closing_move( sf, tangent, v0, std::clamp( c, lo, std::max( hi, c0 + 30.f ) ), duck, k_acc, max_spd, yaw, wish );
		out_cmd                  = *live_cmd;
		out_cmd.m_view_point.m_y = raw_yaw;
		set_world_move( &out_cmd, yaw, wish, duck );
		runner.restore( );
		c_user_cmd probe = out_cmd;
		runner.step( probe, 0, true );
		const bool ok = !( runner.local->get_flags( ) & fl_onground ) && runner.local->get_move_type( ) == e_move_types::move_type_walk;
		out_end_vz    = runner.local->get_velocity( ).m_z;
		runner.restore( );
		return ok;
	}

	bool solve_surf_ride( sim_runner_t& runner, const c_user_cmd* live_cmd, const surf_surface_t& sf, const c_vector& tangent,
	                      const c_vector& mins, const c_vector& maxs, const float pin, const float raw_yaw, const float k_acc, const float max_spd, const bool auto_crouch,
	                      c_user_cmd& out_cmd, bool& out_pinned, float& out_end_vz, const float al_max = FLT_MAX )
	{
		if ( solve_plane_ride( runner, live_cmd, sf, tangent, mins, maxs, pin, raw_yaw, k_acc, max_spd, auto_crouch, out_cmd, out_pinned, out_end_vz, al_max ) )
			return true;
		if ( !sf.touching )
			return false;
		{
			/* a full press that still free falls = nothing under the hull to ride, no search finds it */
			c_user_cmd probe       = *live_cmd;
			probe.m_view_point.m_y = raw_yaw;
			set_world_move( &probe, rad2deg( std::atan2f( -sf.n_xy.m_y, -sf.n_xy.m_x ) ), k_wish_max, ( g_prediction.backup_data.m_flags & fl_ducking ) != 0 );
			runner.restore( );
			runner.step( probe, 0, true );
			const bool falls = !( runner.local->get_flags( ) & fl_onground ) &&
			                   std::fabsf( runner.local->get_velocity( ).m_z - ( g_prediction.backup_data.m_velocity.m_z + 2.f * pin ) ) < 0.01f;
			runner.restore( );
			if ( falls )
				return false;
		}

		n_tick::c_sim_budget budget;
		budget.start( 0.3f, 0.f, n_tick::search_ls, 1.f, true );

		const c_vector o0    = g_prediction.backup_data.m_origin;
		const c_vector v0    = g_prediction.backup_data.m_velocity;
		const bool duck0     = ( g_prediction.backup_data.m_flags & fl_ducking ) != 0;
		const float c0         = closing_vel( sf, v0 );
		const float fwd0       = v0.m_x * tangent.m_x + v0.m_y * tangent.m_y;
		const float tang_yaw   = rad2deg( std::atan2f( tangent.m_y, tangent.m_x ) );
		const float into_cross = tangent.m_x * ( -sf.n_xy.m_y ) - tangent.m_y * ( -sf.n_xy.m_x );
		const float into_sign  = ( into_cross >= 0.f ) ? 1.f : -1.f;
		const bool need_climb  = o0.m_z < sf.top_z - 0.55f;
		const float dt = g_interfaces.m_global_vars_base->m_interval_per_tick;
		const float gap0 = lip_gap( sf, o0, mins, maxs );

		struct score_t {
			bool valid      = false;
			int t1_qual     = 0; /* 2 = tick-1 verified pin, 1 = tick-1 airborne, 0 = tick-1 grounds or unchecked */
			bool crest_lock = false;
			bool pin_ok     = false;
			bool same_duck  = false;
			float z1        = -FLT_MAX;
			float t1_z      = -FLT_MAX;
			float c1_into   = -FLT_MAX;
			float fwd1      = -FLT_MAX;
			float end_vz    = -FLT_MAX;
			c_user_cmd cmd  = { };
		} best;

		const auto better = [ & ]( const score_t& a, const score_t& b ) {
			if ( !b.valid )
				return a.valid;
			if ( !a.valid )
				return false;
			if ( a.t1_qual != b.t1_qual )
				return a.t1_qual > b.t1_qual;
			if ( a.crest_lock != b.crest_lock )
				return a.crest_lock;
			if ( a.pin_ok != b.pin_ok )
				return a.pin_ok;
			if ( a.crest_lock ) {
				if ( std::fabsf( a.fwd1 - b.fwd1 ) > 0.01f )
					return a.fwd1 > b.fwd1;
				if ( std::fabsf( a.z1 - b.z1 ) > 0.03f )
					return a.z1 > b.z1;
				return a.same_duck && !b.same_duck;
			}
			if ( a.pin_ok ) {
				if ( need_climb ) {
					if ( std::fabsf( a.z1 - b.z1 ) > 0.05f )
						return a.z1 > b.z1;
					if ( std::fabsf( a.fwd1 - b.fwd1 ) > 0.01f )
						return a.fwd1 > b.fwd1;
				} else {
					if ( std::fabsf( a.fwd1 - b.fwd1 ) > 0.01f )
						return a.fwd1 > b.fwd1;
					if ( std::fabsf( a.z1 - b.z1 ) > 0.05f )
						return a.z1 > b.z1;
				}
				return a.same_duck && !b.same_duck;
			}
			if ( a.t1_qual == 2 ) {
				if ( std::fabsf( a.t1_z - b.t1_z ) > 0.25f )
					return a.t1_z > b.t1_z;
				if ( std::fabsf( a.fwd1 - b.fwd1 ) > 0.05f )
					return a.fwd1 > b.fwd1;
				if ( std::fabsf( a.c1_into - b.c1_into ) > 0.25f )
					return a.c1_into > b.c1_into;
				return a.same_duck && !b.same_duck;
			}
			if ( std::fabsf( a.t1_z - b.t1_z ) > 0.03f )
				return a.t1_z > b.t1_z;
			const float ra = a.z1 * 3.f + a.end_vz * 0.15f;
			const float rb = b.z1 * 3.f + b.end_vz * 0.15f;
			if ( std::fabsf( ra - rb ) > 0.2f )
				return ra > rb;
			if ( std::fabsf( a.c1_into - b.c1_into ) > 0.25f )
				return a.c1_into > b.c1_into;
			if ( std::fabsf( a.fwd1 - b.fwd1 ) > 0.5f )
				return a.fwd1 > b.fwd1;
			return a.same_duck && !b.same_duck;
		};

		const auto verify_tick1 = [ & ]( const float s1_z, const bool duck_next, float& out_t1_z ) -> int {
			out_t1_z = -FLT_MAX;
			if ( budget.expired( ) || !g_prediction.snapshot_save( 1 ) )
				return 0;

			const float saved_bounds = runner.bounds;
			const c_vector v1        = runner.local->get_velocity( );
			const float c1           = closing_vel( sf, v1 );
			const float fwd1         = v1.m_x * tangent.m_x + v1.m_y * tangent.m_y;
			const float auth1        = k_acc * max_spd * ( duck_next ? k_duck_crop : 1.f );
			const float gap1         = lip_gap( sf, runner.local->get_abs_origin( ), mins, maxs );

			const float targets[ 5 ] = {
				std::min( c1 + auth1, 30.f ),
				24.f,
				c1,
				0.f,
				c1 - auth1,
			};

			int qual         = 0;
			const int n_try  = ( fwd1 > 40.f ) ? 8 : 5;
			const bool near_lip = sf.has_flat_top && std::fabsf( gap1 ) < 0.5f;
			for ( int i = near_lip ? -1 : 0; i < n_try && !budget.expired( ); ++i ) {
				float yaw = raw_yaw, wish = 0.f;
				if ( i == -1 ) {
					press_closing( sf, c1, ( gap1 - 0.001f ) / dt, duck_next, k_acc, yaw, wish );
				} else if ( fwd1 > 40.f ) {
					if ( i == 0 ) {
						yaw  = std::remainderf( tang_yaw + into_sign * 89.2f, 360.f );
						wish = k_wish_max;
					} else if ( i == 1 ) {
						yaw  = std::remainderf( tang_yaw + into_sign * 91.5f, 360.f );
						wish = k_wish_max;
					} else if ( i == 7 ) {
						yaw  = std::remainderf( tang_yaw + into_sign * 98.f, 360.f );
						wish = k_wish_max;
					} else {
						const int ti = i - 2;
						if ( ti != 2 )
							press_closing( sf, c1, targets[ ti ], duck_next, k_acc, yaw, wish );
					}
				} else {
					if ( i != 2 )
						press_closing( sf, c1, targets[ i ], duck_next, k_acc, yaw, wish );
				}

				c_user_cmd p1       = *live_cmd;
				p1.m_view_point.m_y = raw_yaw;
				set_world_move( &p1, yaw, wish, duck_next );

				runner.restore( );
				g_prediction.snapshot_load( 1 );
				runner.bounds = saved_bounds;
				runner.step( p1, 1, true );

				const int fl = runner.local->get_flags( );
				const int mt = runner.local->get_move_type( );
				if ( ( fl & fl_onground ) || mt != e_move_types::move_type_walk )
					continue;

				const c_vector p2 = runner.local->get_abs_origin( );
				const c_vector v2 = runner.local->get_velocity( );
				out_t1_z          = std::max( out_t1_z, p2.m_z );
				const float hold_z = need_climb ? s1_z - 0.12f : std::max( s1_z - 0.12f, sf.top_z - 0.65f );
				if ( v2.m_z >= pin - 1.5f && v2.m_z <= 35.f && p2.m_z >= hold_z && p2.m_z <= sf.top_z + 0.65f &&
				     ( !near_lip || lip_gap( sf, p2, mins, maxs ) <= k_dist_eps ) &&
				     ( v2.length_2d( ) > 0.f || fwd1 == 0.f ) )
					return 2;
				if ( v2.m_z >= pin - 20.f )
					qual = std::max( qual, 1 );
			}
			return qual;
		};

		const auto eval_move = [ & ]( const float yaw, const float wish, const bool duck, const bool check_t1 ) -> score_t {
			if ( budget.expired( ) )
				return score_t{ };

			runner.restore( );
			c_user_cmd probe       = *live_cmd;
			probe.m_view_point.m_y = raw_yaw;
			set_world_move( &probe, yaw, wish, duck );
			const c_user_cmd first_cmd = probe;

			runner.step( probe, 0, true );
			const int fl = runner.local->get_flags( );
			const int mt = runner.local->get_move_type( );
			if ( ( fl & fl_onground ) || mt != e_move_types::move_type_walk )
				return score_t{ };

			const c_vector p1 = runner.local->get_abs_origin( );
			const c_vector v1 = runner.local->get_velocity( );

			score_t s;
			s.valid      = true;
			s.z1         = p1.m_z;
			s.end_vz     = v1.m_z;
			s.c1_into    = closing_vel( sf, v1 );
			s.fwd1       = v1.m_x * tangent.m_x + v1.m_y * tangent.m_y;
			s.crest_lock = ( v1.m_z >= pin - 0.65f && v1.m_z <= 35.f &&
			                 p1.m_z >= sf.top_z - 0.60f && p1.m_z <= sf.top_z + 0.65f &&
			                 ( !need_climb || p1.m_z >= o0.m_z ) );
			s.pin_ok     = s.crest_lock || ( v1.m_z >= pin - 5.5f && v1.m_z <= 35.f && p1.m_z >= o0.m_z - 0.30f &&
			                                 p1.m_z <= sf.top_z + 0.65f );
			s.same_duck  = duck == duck0;
			s.cmd        = first_cmd;

			if ( check_t1 ) {
				const bool duck1 = ( fl & fl_ducking ) != 0;
				s.t1_qual        = verify_tick1( p1.m_z, duck1, s.t1_z );
			}

			if ( better( s, best ) )
				best = s;
			return s;
		};

		const auto eval_press = [ & ]( const float c_target, const bool duck, const bool check_t1 ) -> score_t {
			float y = 0.f, w = 0.f;
			press_closing( sf, c0, c_target, duck, k_acc, y, w );
			return eval_move( y, w, duck, check_t1 );
		};

		const auto search_stance = [ & ]( const bool duck ) {
			if ( budget.expired( ) )
				return;

			const float crop     = duck ? k_duck_crop : 1.f;
			const float auth     = k_acc * max_spd * crop;
			const float wish_cap = std::min( k_wish_max * crop, max_spd );
			const float c_lo_lim = c0 - auth;
			const float c_hi_lim = std::max( c0, std::min( c0 + auth, 30.f ) );

			// A fixed yaw can gradually carry the hull off a steep bevel.
			// Re-center on the measured lip before spending time on the fan.
			if ( sf.has_flat_top && duck == duck0 && std::fabsf( gap0 ) < 0.5f ) {
				for ( float target : { 0.001f, 0.004f, 0.012f, 0.02f } ) {
					if ( budget.expired( ) )
						break;
					const float closing = ( gap0 - target ) / dt;
					float yaw = 0.f, wish = 0.f;
					make_wallstrafe_move( sf, tangent, v0, closing, duck, k_acc, max_spd, yaw, wish );
					eval_move( yaw, wish, duck, true );
				}
			}

			/* 1. Analytical wall-strafe candidates first (wc gives unit direction cosines -> pass full k_wish_max) */
			const auto ws_opt = n_tb::wallstrafe::candidates( c0, fwd0, wish_cap, k_acc );
			for ( const auto& wc : ws_opt ) {
				if ( budget.expired( ) )
					break;
				if ( wc.gain <= 0.f )
					continue;
				const float wx = -sf.n_xy.m_x * wc.into + tangent.m_x * wc.along;
				const float wy = -sf.n_xy.m_y * wc.into + tangent.m_y * wc.along;
				if ( std::hypot( wx, wy ) > 1e-4f )
					eval_move( rad2deg( std::atan2f( wy, wx ) ), k_wish_max, duck, true );
			}

			/* 2. Dense forward autostrafe angle fan in the zero-sag sweet spot */
			{
				const float opt_deg = rad2deg( std::acosf( std::clamp( 15.f / std::max( fwd0, 30.f ), 0.f, 0.99f ) ) );
				const float raw_angs[] = {
					89.8f,
					89.5f,
					89.2f,
					88.9f,
					88.6f,
					88.3f,
					88.0f,
					87.6f,
					87.2f,
					86.5f,
					85.0f,
					82.0f,
					75.0f,
					60.0f,
					std::clamp( opt_deg, 20.f, 89.8f ),
				};
				float tested_ang[ 20 ]{ };
				int n_ang = 0;
				for ( const float ang : raw_angs ) {
					if ( budget.expired( ) )
						break;
					bool dup = false;
					for ( int i = 0; i < n_ang; ++i ) {
						if ( std::fabsf( tested_ang[ i ] - ang ) < 0.15f ) {
							dup = true;
							break;
						}
					}
					if ( dup )
						continue;
					tested_ang[ n_ang++ ] = ang;
					eval_move( std::remainderf( tang_yaw + into_sign * ang, 360.f ), k_wish_max, duck, true );
				}
			}

			/* 3. Fast aligned_wish speed checks around common inward targets */
			for ( const float raw_ct : { 28.f, 24.f, 18.f, 10.f } ) {
				if ( budget.expired( ) )
					break;
				const float ct = std::clamp( raw_ct, c_lo_lim, c_hi_lim );
				float ws_yaw = 0.f, ws_wish = 0.f;
				if ( make_wallstrafe_move( sf, tangent, v0, ct, duck, k_acc, max_spd, ws_yaw, ws_wish ) )
					eval_move( ws_yaw, ws_wish, duck, true );
			}

			/* Walk-off / low-closing inward pull-in: only evaluate heavy recovery/braking if no crest-locked strafe was found */
			if ( c0 < 12.f && o0.m_z >= sf.top_z - 1.5f ) {
				if ( !best.valid || best.t1_qual < 2 || !best.crest_lock ) {
					eval_press( c_hi_lim, duck, true );
					float ty = 0.f, tw = 0.f;
					turn_closing( sf, v0, 30.f, duck, k_acc, ty, tw );
					eval_move( ty, tw, duck, true );
				}
				if ( fwd0 > 20.f && ( !best.valid || best.t1_qual < 2 ) ) {
					for ( const float ang : { 115.f, 128.f, 145.f } ) {
						if ( budget.expired( ) )
							break;
						eval_move( std::remainderf( tang_yaw + into_sign * ang, 360.f ), k_wish_max, duck, true );
					}
				}
			}

			/* 4. >90 deg high-lift angle fan only when climbing back up or no crest-locked strafe was found yet */
			if ( fwd0 > 40.f && ( need_climb || !best.valid || best.t1_qual < 2 || !best.crest_lock ) ) {
				for ( const float ang : { 90.5f, 91.5f, 93.f, 96.f, 102.f } ) {
					if ( budget.expired( ) )
						break;
					eval_move( std::remainderf( tang_yaw + into_sign * ang, 360.f ), k_wish_max, duck, true );
				}
			}

			/* 5. Boundary bisections & fallback closing presses only if we still lack a crest-locked 2-tick solution */
			if ( !best.valid || best.t1_qual < 2 || !best.crest_lock ) {
				float c_edge      = c_hi_lim;
				const score_t shi = eval_press( c_hi_lim, duck, false );
				const score_t slo = eval_press( c_lo_lim, duck, false );
				if ( !shi.valid && slo.valid ) {
					float lo = c_lo_lim;
					float hi = c_hi_lim;
					for ( int it = 0; it < 12 && !budget.expired( ); ++it ) {
						const float mid = 0.5f * ( lo + hi );
						if ( eval_press( mid, duck, false ).valid )
							lo = mid;
						else
							hi = mid;
					}
					c_edge = lo;
				} else if ( !shi.valid && !slo.valid ) {
					c_edge = c0;
				}

				float c_safe        = c_edge;
				const score_t sedge = eval_press( c_edge, duck, true );
				if ( sedge.t1_qual == 0 ) {
					const score_t slo2 = eval_press( c_lo_lim, duck, true );
					if ( slo2.t1_qual >= 1 ) {
						float lo = c_lo_lim;
						float hi = c_edge;
						for ( int it = 0; it < 8 && !budget.expired( ); ++it ) {
							const float mid = 0.5f * ( lo + hi );
							if ( eval_press( mid, duck, true ).t1_qual >= 1 )
								lo = mid;
							else
								hi = mid;
						}
						c_safe = lo;
					}
				}

				const float cs_list[ 11 ] = {
					c_safe,
					c_safe - 0.25f,
					c_safe - 1.f,
					c_safe - 2.5f,
					c_safe - 6.f,
					c_safe - 12.f,
					c_safe - 20.f,
					29.f,
					25.f,
					20.f,
					0.f,
				};
				float tested_c[ 12 ]{ };
				int n_tested = 0;
				for ( const float raw_ct : cs_list ) {
					if ( budget.expired( ) )
						break;
					const float ct = std::clamp( raw_ct, c_lo_lim, c_hi_lim );
					bool dup       = false;
					for ( int i = 0; i < n_tested; ++i ) {
						if ( std::fabsf( tested_c[ i ] - ct ) < 0.15f ) {
							dup = true;
							break;
						}
					}
					if ( dup )
						continue;
					tested_c[ n_tested++ ] = ct;

					float ws_yaw = 0.f, ws_wish = 0.f;
					if ( make_wallstrafe_move( sf, tangent, v0, ct, duck, k_acc, max_spd, ws_yaw, ws_wish ) )
						eval_move( ws_yaw, ws_wish, duck, true );
				}

				for ( const float raw_ct : { c_safe, c_safe - 1.f, c_safe - 4.f, 0.f } ) {
					if ( budget.expired( ) )
						break;
					eval_press( std::clamp( raw_ct, c_lo_lim, c_hi_lim ), duck, true );
				}
				eval_move( tang_yaw, 0.f, duck, true );
				eval_move( tang_yaw, k_wish_max, duck, true );
			}
		};

		search_stance( duck0 );
		const bool allow_flip_duck = !( !duck0 && o0.m_z > sf.top_z - 0.5f && o0.m_z <= sf.top_z + 2.5f );
		if ( auto_crouch && allow_flip_duck && !budget.expired( ) && ( !best.valid || best.t1_qual < 2 || !best.pin_ok ) )
			search_stance( !duck0 );

		runner.restore( );
		if ( !best.valid )
			return false;

		out_cmd    = best.cmd;
		out_pinned = best.crest_lock || ( best.pin_ok && best.end_vz >= pin - 6.0f && best.end_vz <= 35.f );
		out_end_vz = best.end_vz;
		return true;
	}
}

void n_movement::impl_t::les_surf( c_user_cmd* cmd )
{
	g_les_surf_owns   = false;
	g_les_surf_pinned = false;

	const bool armed = cmd && g_ctx.m_local && g_ctx.m_local->is_alive( ) && GET_VARIABLE( g_variables.m_les_surf, bool ) &&
	                   !g_ctx.m_eject_restoring && g_input.check_input( &GET_VARIABLE( g_variables.m_les_surf_key, key_bind_t ) );

	g_prediction.sync_arm( n_prediction::impl_t::k_sync_ls, armed );

	if ( !armed || ( g_prediction.backup_data.m_flags & fl_onground ) ||
	     g_prediction.backup_data.m_move_type != e_move_types::move_type_walk || g_air_stuck_owns_cmd ) {
		if ( armed )
			ls_lost( ( g_prediction.backup_data.m_flags & fl_onground ) ? "touched ground (fl_onground)" : "movetype/air-stuck",
			         g_prediction.backup_data.m_origin.m_z, g_prediction.backup_data.m_velocity.m_z );
		else
			ls_lost( "key up", g_prediction.backup_data.m_origin.m_z, g_prediction.backup_data.m_velocity.m_z );
		s_mem_lip = surf_surface_t{ };
		clear_pin_plan( );
		g_les_surf_pin_cmd = -1;
		s_ls_sent.cmd      = -1;
		s_viz.active       = false;
		return;
	}

	if ( !g_interfaces.m_global_vars_base || g_interfaces.m_global_vars_base->m_interval_per_tick <= 0.f )
		return;

	auto* const col = g_ctx.m_local->get_collideable( );
	if ( !col )
		return;

	const float dt      = g_interfaces.m_global_vars_base->m_interval_per_tick;
	const float grav    = g_convars[ HASH_BT( "sv_gravity" ) ] ? g_convars[ HASH_BT( "sv_gravity" ) ]->get_float( ) : 800.f;
	const float pin     = g_prediction.get_engine_target_predict_z_velocity( );
	const c_vector o0   = g_prediction.backup_data.m_origin;
	const c_vector v0   = g_prediction.backup_data.m_velocity;
	const c_vector mins = col->get_obb_mins( );
	const c_vector maxs = col->get_obb_maxs( );

	const float range       = std::clamp( GET_VARIABLE( g_variables.m_les_surf_range, float ), 32.f, 384.f );
	const bool auto_crouch  = GET_VARIABLE( g_variables.m_les_surf_auto_crouch, bool );
	s_user_duck             = auto_crouch ? -1 : ( cmd->m_buttons & in_duck ) != 0;
	surf_surface_t sf       = scan_surf_surface( g_ctx.m_local, o0, v0, range, dt, grav, pin );

	const bool ducked = ( g_prediction.backup_data.m_flags & fl_ducking ) != 0;
	if ( !auto_crouch && s_next_pin.duck != ducked )
		clear_pin_plan( );
	const bool planned = s_next_pin.cmd == cmd->m_command_number && s_mem_lip.found;
	if ( planned ) {
		sf = s_mem_lip;
	} else if ( sf.found && s_mem_lip.found && s_mem_lip.has_flat_top && !sf.has_flat_top &&
	            ( sf.n_xy.m_x * s_mem_lip.n_xy.m_x + sf.n_xy.m_y * s_mem_lip.n_xy.m_y ) >= 0.90f &&
	            sf.top_z < s_mem_lip.top_z - 0.5f && o0.m_z >= s_mem_lip.top_z - 6.f ) {
		const bool keep_touch = sf.touching;
		sf                    = slid_lip( s_mem_lip, o0 );
		sf.touching           = keep_touch;
		ls_filter_t filter( g_ctx.m_local );
		arrival_ok( filter, sf, o0, v0, maxs, grav, pin, dt ); /* its entry time is this tick's, not the kept one */
	} else if ( sf.found && !sf.touching && s_mem_lip.found && sf.n_xy.m_x * s_mem_lip.n_xy.m_x + sf.n_xy.m_y * s_mem_lip.n_xy.m_y < 0.9f ) {
		/* another face came into view on the way down: only when your travel fits it better than the one you are already lined up for */
		surf_surface_t kept = slid_lip( s_mem_lip, o0 );
		ls_filter_t filter( g_ctx.m_local );
		if ( std::fabsf( closing_vel( kept, v0 ) ) < std::fabsf( closing_vel( sf, v0 ) ) && std::fabsf( lip_gap( kept, o0, mins, maxs ) ) <= range &&
		     arrival_ok( filter, kept, o0, v0, maxs, grav, pin, dt ) ) {
			kept.touching = false;
			sf            = kept;
		}
	}

	if ( !sf.found ) {
		ls_lost( "no surfable surface in range (end of prop / fell off)", o0.m_z, v0.m_z );
		clear_pin_plan( );
		s_ls_sent.cmd = -1;
		s_viz.active  = false;
		return;
	}

	s_mem_lip = sf;

	/* Let the upward launch phase of a jump clear cleanly before catching/surfing. */
	if ( !sf.touching && v0.m_z > 120.f ) {
		clear_pin_plan( );
		s_ls_sent.cmd = -1;
		return;
	}

	sim_runner_t runner;
	runner.local     = g_ctx.m_local;
	runner.frame     = g_interfaces.m_prediction->m_commands_predicted - 1;
	runner.base_tick = g_ctx.m_local->get_tick_base( );
	runner.bounds    = g_prediction.m_real_max_speed;
	runner.restore( );

	const float air_accel = g_convars[ HASH_BT( "sv_airaccelerate" ) ] ? g_convars[ HASH_BT( "sv_airaccelerate" ) ]->get_float( ) : 12.f;
	const float k_acc     = air_accel * dt * std::max( runner.local->get_surface_friction( ), 0.01f );
	const float max_spd   = ls_max_speed( runner.local );

	const float raw_yaw = g_ctx.old_view_point.m_y;
	const bool steer    = g_input.check_input( &GET_VARIABLE( g_variables.m_les_surf_steer_key, key_bind_t ) );
	/* the corner ahead on the last ticks: its face, and the way on along it ( you get there with no speed along it to tell ) */
	static struct {
		int cmd = -1;
		c_vector n_xy = { }, tangent = { };
	} s_corner;
	if ( steer && s_corner.cmd >= 0 && cmd->m_command_number - s_corner.cmd <= static_cast< int >( 0.25f / dt ) && cmd->m_command_number > s_corner.cmd &&
	     sf.n_xy.m_x * s_corner.n_xy.m_x + sf.n_xy.m_y * s_corner.n_xy.m_y > 0.95f ) {
		s_last_tangent   = s_corner.tangent;
		s_last_tang_time = g_interfaces.m_global_vars_base->m_real_time;
	}
	c_vector tangent    = pick_forward_tangent( sf.n_xy, v0, raw_yaw, m_user_forward_move_raw, m_user_side_move_raw, steer );

	/* the end of the slope ahead: around the corner with the steer key, back with turn back on, else off it */
	float al_max = FLT_MAX, left = 0.f;
	{
		static c_vector s_back = { };
		static int s_back_cmd  = -1;
		ls_filter_t filter( g_ctx.m_local );
		const auto along_of = [ & ]( const c_vector& v ) { return v.m_x * tangent.m_x + v.m_y * tangent.m_y; };
		const auto reach    = [ & ]( const slope_run_t& run ) {
			const float a = o0.m_y * sf.n_xy.m_x - o0.m_x * sf.n_xy.m_y;
			return ( tangent.m_x * -sf.n_xy.m_y + tangent.m_y * sf.n_xy.m_x > 0.f ? run.a1 - a : a - run.a0 ) + along_ext( sf, maxs );
		};
		const slope_run_t run = slope_run( filter, sf );
		left                  = reach( run );
		const bool riding     = sf.touching && run.a1 > run.a0 && !planned && sf.entry <= 0.f && o0.m_z <= sf.top_z + 0.5f;
		/* u/s a tick left for braking under the press that holds the slope */
		const float acc   = air_accel * dt * max_spd * ( ducked && !auto_crouch ? k_duck_crop : 1.f );
		const float hold  = std::min( -2.f * pin * std::sqrtf( 1.f - sf.n.m_z * sf.n.m_z ) / sf.n.m_z, 0.9f * acc );
		const float brake = 0.85f * std::sqrtf( acc * acc - hold * hold ) / dt;
		const float speed = along_of( v0 );
		const float stop  = speed * speed / ( 2.f * brake ) + 2.f * speed * dt;
		surf_surface_t next;
		c_vector next_tangent;
		float off = 0.f, facing = 0.f;
		if ( riding && steer && speed > -30.f && left < std::max( stop, 0.f ) + 32.f && next_slope( filter, sf, tangent, o0, left, mins, maxs, next, next_tangent, off, facing ) ) {
			const float slow = 25.f / facing;
			s_corner         = { cmd->m_command_number, next.n_xy, next_tangent };
			if ( off >= -0.05f ) {
				sf             = next;
				sf.touching    = true;
				s_mem_lip      = sf;
				tangent        = next_tangent;
				s_last_tangent = tangent;
				botox_dbg_log( "LSURF: corner off=%.2f org=%.2f %.2f %.2f vel=%.1f %.1f", off, o0.m_x, o0.m_y, o0.m_z, v0.m_x, v0.m_y );
			} else {
				const float room = std::max( -off / ( std::sqrtf( 1.f - next.n.m_z * next.n.m_z ) * facing ) - speed * dt, 0.f );
				al_max           = std::sqrtf( slow * slow + 2.f * brake * room );
			}
		} else if ( riding && GET_VARIABLE( g_variables.m_les_surf_turn_back, bool ) ) {
			const bool held = steer && ( std::fabsf( m_user_forward_move_raw ) > 10.f || std::fabsf( m_user_side_move_raw ) > 10.f );
			if ( !held && s_back_cmd == cmd->m_command_number - 1 && along_of( s_back ) < 0.f )
				tangent = tangent * -1.f; /* still braking out of the last turn */
			else if ( !held ) {
				/* a wall before the slope's end ends it too */
				trace_t tr{ };
				ray_t ahead( o0 + sf.n_xy * 0.5f, o0 + sf.n_xy * 0.5f + tangent * ( stop + 8.f ), mins, maxs );
				g_interfaces.m_engine_trace->trace_ray( ahead, mask_playersolid, &filter, &tr );
				if ( std::min( left, tr.m_start_solid ? left : tr.m_fraction >= 1.f ? left : tr.m_fraction * ( stop + 8.f ) ) < stop + 1.f ) {
					tangent = tangent * -1.f;
					botox_dbg_log( "LSURF: turn back left=%.1f speed=%.1f org=%.2f %.2f %.2f", left, speed, o0.m_x, o0.m_y, o0.m_z );
				}
			}
			if ( !held && along_of( v0 ) < 30.f ) {
				s_back         = tangent;
				s_back_cmd     = cmd->m_command_number;
				s_last_tangent = tangent;
			}
		}
	}
	const float half_h     = maxs.m_z * 0.5f;

	int k_cross    = -1;
	float f0       = 0.f;
	float zc       = o0.m_z;
	const bool has_cross   = crossing_ticks( sf.top_z, o0.m_z, v0.m_z, half_h, pin, dt, k_cross, f0, &zc );
	// A planned second command can start within half a unit of the top.
	const bool catch_phase = planned || ( o0.m_z > sf.top_z + 0.5f && has_cross && ( !sf.touching || v0.m_z < -45.f ) );

	c_user_cmd chosen       = *cmd;
	chosen.m_view_point.m_y = raw_yaw;
	bool pinned             = false;
	bool took               = false;
	bool catch_mode         = catch_phase;
	float end_vz            = v0.m_z;

	if ( sf.entry > 1.5f * dt && !planned ) {
		clear_pin_plan( );
		catch_mode = true;
		took       = solve_entry( runner, cmd, sf, tangent, mins, maxs, grav, raw_yaw, k_acc, max_spd, chosen, end_vz );
	} else if ( catch_phase ) {
		took = solve_lip_catch( runner, cmd, sf, tangent, mins, maxs, pin, raw_yaw, k_acc, max_spd,
		                        auto_crouch, k_cross, zc, chosen, pinned, end_vz );
		if ( !took && planned && !has_cross )
			took = solve_surf_ride( runner, cmd, sf, tangent, mins, maxs, pin, raw_yaw, k_acc, max_spd, auto_crouch, chosen, pinned, end_vz );
	} else {
		clear_pin_plan( );
		took = solve_surf_ride( runner, cmd, sf, tangent, mins, maxs, pin, raw_yaw, k_acc, max_spd, auto_crouch, chosen, pinned, end_vz, al_max );
	}

	if ( !took ) {
		const float gap = lip_gap( sf, o0, mins, maxs );
		if ( sf.touching || ( o0.m_z <= sf.top_z + 12.f && std::fabsf( gap ) <= 8.f ) ) {
			const float c0  = closing_vel( sf, v0 );
			const bool duck = ( g_prediction.backup_data.m_flags & fl_ducking ) != 0;
			const float tg_c = ( o0.m_z > sf.top_z + 0.5f && gap <= 0.f ) ? ( c0 - k_acc * max_spd * ( duck ? k_duck_crop : 1.f ) ) : c0;
			float fb_yaw = 0.f, fb_wish = 0.f;
			make_wallstrafe_move( sf, tangent, v0, tg_c, duck, k_acc, max_spd, fb_yaw, fb_wish );
			set_world_move( &chosen, fb_yaw, fb_wish, duck );
			runner.restore( );
			c_user_cmd probe = chosen;
			runner.step( probe, 0 );
			end_vz = runner.local->get_velocity( ).m_z;
			took = !( runner.local->get_flags( ) & fl_onground ) && runner.local->get_move_type( ) == e_move_types::move_type_walk;
			runner.restore( );
			if ( !took ) {
				ls_lost( "fallback would land or leave walk", o0.m_z, v0.m_z );
				s_ls_sent.cmd = -1;
				s_viz.active = false;
				return;
			}
			ls_con( false, "fallback push (no solution) | top=%.1f z=%.1f gap=%.2f kc=%d vz=%.1f", sf.top_z, o0.m_z, gap, k_cross, v0.m_z );
		} else {
			runner.restore( );
			ls_lost( catch_mode ? "catch out of reach" : "ride: no solution", o0.m_z, v0.m_z );
			s_ls_sent.cmd = -1;
			s_viz.active  = false;
			return;
		}
	}

	runner.restore( );

	{
		const int new_state     = pinned ? 3 : ( catch_mode ? 1 : 2 );
		if ( new_state == 3 && s_ls_state != 3 )
			++g_ls_fired;
		static float s_last_con = -1.f;
		const float now_rt      = g_interfaces.m_global_vars_base->m_real_time;
		const bool changed      = new_state != s_ls_state;
		const float gap         = lip_gap( sf, o0, mins, maxs );
		const float fwd         = v0.m_x * tangent.m_x + v0.m_y * tangent.m_y;
		if ( changed || s_last_con < 0.f || now_rt - s_last_con >= 0.25f ) {
			s_last_con = now_rt;
			ls_con( new_state == 3 || catch_mode,
			        "%s%s | nz=%.2f z=%.1f top=%.1f gap=%.2f kc=%d vz=%.1f->%.1f fwd=%.0f",
			        changed ? "-> " : "",
			        new_state == 3 ? "PIN (holding top)" : ( new_state == 1 ? "catch plan" : "ride" ),
			        sf.n.m_z, o0.m_z, sf.top_z, gap, k_cross, v0.m_z, end_vz, fwd );
		}
		s_ls_state = new_state;
	}

	{
		static float s_last_log = -1.f;
		const float now_rt      = g_interfaces.m_global_vars_base->m_real_time;
		if ( s_last_log < 0.f || now_rt - s_last_log >= 0.25f ) {
			s_last_log = now_rt;
			botox_dbg_log( "LSURF: %s pin=%d touch=%d flat=%d kc=%d nz=%.2f top=%.1f z=%.1f vz=%.1f->%.1f gap=%.2f cl=%.1f along=%.1f left=%.0f entry=%.2f steer=%d org=%.3f %.3f",
			               catch_mode ? "catch" : "ride", pinned ? 1 : 0, sf.touching ? 1 : 0,
			               sf.has_flat_top ? 1 : 0, k_cross, sf.n.m_z, sf.top_z, o0.m_z, v0.m_z, end_vz, lip_gap( sf, o0, mins, maxs ), closing_vel( sf, v0 ),
			               v0.m_x * tangent.m_x + v0.m_y * tangent.m_y, left, sf.entry, steer ? 1 : 0, o0.m_x, o0.m_y );
		}
	}

	cmd->m_forward_move = chosen.m_forward_move;
	cmd->m_side_move    = chosen.m_side_move;
	cmd->m_buttons      = ( cmd->m_buttons & ~( in_forward | in_back | in_moveleft | in_moveright | in_duck | in_speed ) ) |
	                 ( chosen.m_buttons & ( in_forward | in_back | in_moveleft | in_moveright | in_duck ) );

	++s_ride_ticks;
	s_ride_left       = left;
	g_les_surf_owns   = true;
	g_les_surf_pinned = pinned;
	if ( pinned )
		g_les_surf_pin_cmd = cmd->m_command_number;
	else if ( cmd->m_command_number < g_les_surf_pin_cmd )
		g_les_surf_pin_cmd = -1;

	s_ls_sent.cmd     = cmd->m_command_number;
	s_ls_sent.buttons = cmd->m_buttons;
	s_ls_sent.yaw     = raw_yaw;
	s_ls_sent.fwd     = cmd->m_forward_move;
	s_ls_sent.side    = cmd->m_side_move;

	s_viz.time       = g_interfaces.m_global_vars_base->m_real_time;
	s_viz.active     = true;
	s_viz.pinned     = pinned;
	s_viz.catch_mode = catch_mode;
	s_viz.pos        = sf.lip_pos;
	s_viz.n_xy       = sf.n_xy;
	s_viz.tangent    = tangent;
	s_viz.crest_z    = sf.top_z;
	s_viz.nz         = sf.n.m_z;
	s_viz.end_vz     = end_vz;
}

void les_surf_final_stamp( c_user_cmd* cmd )
{
	if ( !cmd || s_ls_sent.cmd != cmd->m_command_number )
		return;

	constexpr int k_keys = in_forward | in_back | in_moveleft | in_moveright | in_duck | in_speed;
	if ( cmd->m_view_point.m_y == s_ls_sent.yaw ) {
		cmd->m_forward_move = s_ls_sent.fwd;
		cmd->m_side_move    = s_ls_sent.side;
	} else {
		const float delta   = deg2rad( cmd->m_view_point.m_y - s_ls_sent.yaw );
		const float c       = std::cosf( delta );
		const float s       = std::sinf( delta );
		cmd->m_forward_move = s_ls_sent.fwd * c - s_ls_sent.side * s;
		cmd->m_side_move    = s_ls_sent.fwd * s + s_ls_sent.side * c;
	}
	cmd->m_buttons = ( cmd->m_buttons & ~k_keys ) | ( s_ls_sent.buttons & k_keys );
}

void les_surf_render( )
{
	if ( !GET_VARIABLE( g_variables.m_les_surf, bool ) || !GET_VARIABLE( g_variables.m_les_surf_visualize, bool ) ||
	     !g_ctx.m_local || !g_ctx.m_local->is_alive( ) || !g_interfaces.m_global_vars_base ||
	     !g_interfaces.m_engine_client->is_in_game( ) )
		return;

	const float age = g_interfaces.m_global_vars_base->m_real_time - s_viz.time;
	if ( s_viz.time < 0.f || age < 0.f || age > 0.2f || !s_viz.active )
		return;

	const c_color& base_col  = GET_VARIABLE( g_variables.m_les_surf_visualize_color, c_color );
	const unsigned int color = s_viz.pinned ? c_color( 90, 255, 130, 255 ).get_u32( ) : base_col.get_u32( );

	const c_vector p0 = s_viz.pos - s_viz.tangent * 24.f;
	const c_vector p1 = s_viz.pos + s_viz.tangent * 24.f;
	c_vector_2d s0, s1, sp, sn;
	if ( g_render.world_to_screen( p0, s0 ) && g_render.world_to_screen( p1, s1 ) )
		g_render.m_draw_data.emplace_back( e_draw_type::draw_type_line,
		                                   std::make_any< line_draw_object_t >( line_draw_object_t{ s0, s1, color, 2.f } ) );

	if ( g_render.world_to_screen( s_viz.pos, sp ) ) {
		if ( g_render.world_to_screen( s_viz.pos + s_viz.n_xy * 12.f, sn ) )
			g_render.m_draw_data.emplace_back( e_draw_type::draw_type_line,
			                                   std::make_any< line_draw_object_t >( line_draw_object_t{ sp, sn, color, 1.5f } ) );

		g_render.m_draw_data.emplace_back(
		    e_draw_type::draw_type_filled_circle,
		    std::make_any< filled_circle_draw_object_t >( filled_circle_draw_object_t( sp, 3.f, color, 12 ) ) );

		if ( auto* const font = g_render.m_fonts[ e_font_names::font_name_verdana_11 ]; font ) {
			const char* mode = s_viz.pinned ? "pin" : ( s_viz.catch_mode ? "catch" : "ride" );
			char label[ 64 ]{ };
			std::snprintf( label, sizeof( label ), "edge glide %s nz=%.2f vz=%.1f", mode, s_viz.nz, s_viz.end_vz );
			text_draw_object_t text;
			text.m_font       = font;
			text.m_position   = c_vector_2d( sp.m_x - font->CalcTextSizeA( font->FontSize, FLT_MAX, 0.f, label ).x * 0.5f, sp.m_y - font->FontSize - 4.f );
			text.m_text       = label;
			text.m_color      = color;
			text.m_draw_flags = text_flag_dropshadow;
			g_render.m_draw_data.emplace_back( e_draw_type::draw_type_text, std::make_any< text_draw_object_t >( text ) );
		}
	}
}
