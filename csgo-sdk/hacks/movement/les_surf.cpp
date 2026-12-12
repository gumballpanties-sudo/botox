#include "movement_internal.h"
#include "texturebug_common.h"
#include "texturebug_wallstrafe.h"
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
	constexpr int k_ride_horizon  = 3;

	int s_ls_state = 0; /* 0 idle, 1 catch, 2 ride, 3 pin */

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
		                                             "[lsurf] " );
		g_interfaces.m_convar->console_color_printf( c_unsigned_char_color( 230, 230, 230, 255 ), "%s", buf );
	}

	void ls_lost( const char* reason, const float z, const float vz )
	{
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
		int until_cmd = -1;
		surf_surface_t sf{ };
		c_vector tangent{ };
	} s_dead_step;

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

	void clear_dead_step( )
	{
		s_dead_step.until_cmd = -1;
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

	void set_world_move( c_user_cmd* cmd, const float world_yaw, const float wish, const bool duck )
	{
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
		const c_vector surf_pt = is_hull_hit
		                             ? c_vector( hit_end.m_x - base_nxy.m_x * trace_ext, hit_end.m_y - base_nxy.m_y * trace_ext, hit_end.m_z )
		                             : hit_end;

		c_vector best_pt = surf_pt;
		c_vector best_n  = hit_n;
		float cur_z      = hit_end.m_z;
		float s_surf     = 0.f;
		bool seen_surf   = !is_hull_hit;

		const auto trace_down = [ & ]( const float s, const float z_hi, const float z_lo, trace_t& tr ) {
			const float x = surf_pt.m_x - base_nxy.m_x * s;
			const float y = surf_pt.m_y - base_nxy.m_y * s;
			ray_t ray( c_vector( x, y, z_hi ), c_vector( x, y, z_lo ) );
			g_interfaces.m_engine_trace->trace_ray( ray, mask_playersolid, &filter, &tr );
		};

		for ( float s = 0.f; s <= 32.f; s += 2.f ) {
			trace_t tr{ };
			trace_down( s, cur_z + 6.f, cur_z - 12.f, tr );

			if ( tr.m_start_solid || botox_is_ladder_trace( tr ) )
				break;
			if ( tr.m_fraction >= 1.f ) {
				if ( !seen_surf && s <= 10.f )
					continue;
				break;
			}

			if ( tr.m_plane.m_normal.m_z >= k_surf_nz_max ) {
				if ( tr.m_end.m_z >= cur_z - 1.5f && tr.m_end.m_z <= cur_z + 8.f ) {
					float lo         = s_surf;
					float hi         = s;
					c_vector flat_pt = tr.m_end;
					for ( int it = 0; it < 8; ++it ) {
						const float mid = 0.5f * ( lo + hi );
						trace_t mtr{ };
						trace_down( mid, cur_z + 6.f, cur_z - 12.f, mtr );
						if ( !mtr.m_start_solid && mtr.m_fraction < 1.f && !botox_is_ladder_trace( mtr ) &&
						     mtr.m_plane.m_normal.m_z >= k_surf_nz_max && mtr.m_end.m_z >= cur_z - 1.5f &&
						     mtr.m_end.m_z <= cur_z + 8.f ) {
							hi      = mid;
							flat_pt = mtr.m_end;
						} else {
							lo = mid;
						}
					}

					const float top_z      = flat_pt.m_z;
					const c_vector n_xy    = horiz_unit( best_n );
					const float player_ext = -( std::min( n_xy.m_x * player_mins.m_x, n_xy.m_x * player_maxs.m_x ) +
					                            std::min( n_xy.m_y * player_mins.m_y, n_xy.m_y * player_maxs.m_y ) );
					const c_vector c_base( flat_pt.m_x + n_xy.m_x * player_ext, flat_pt.m_y + n_xy.m_y * player_ext, top_z );

					float h_lo = -2.f;
					float h_hi = 2.f;
					for ( int it = 0; it < 16; ++it ) {
						const float mid = 0.5f * ( h_lo + h_hi );
						const c_vector hc( c_base.m_x + n_xy.m_x * mid, c_base.m_y + n_xy.m_y * mid, top_z );
						trace_t htr{ };
						ray_t hray( c_vector( hc.m_x, hc.m_y, top_z + 2.5f ), c_vector( hc.m_x, hc.m_y, top_z - 2.5f ),
						            player_mins, player_maxs );
						g_interfaces.m_engine_trace->trace_ray( hray, mask_playersolid, &filter, &htr );
						if ( !htr.m_start_solid && htr.m_fraction < 1.f && !botox_is_ladder_trace( htr ) &&
						     htr.m_plane.m_normal.m_z >= k_surf_nz_max )
							h_lo = mid;
						else
							h_hi = mid;
					}

					const c_vector o_edge( c_base.m_x + n_xy.m_x * h_hi, c_base.m_y + n_xy.m_y * h_hi, top_z );
					out.found        = true;
					out.has_flat_top = true;
					out.n            = best_n;
					out.n_xy         = n_xy;
					out.top_z        = top_z;
					out.lip_d        = o_edge.m_x * n_xy.m_x + o_edge.m_y * n_xy.m_y - player_ext;
					out.lip_pos      = c_vector( o_edge.m_x - n_xy.m_x * player_ext, o_edge.m_y - n_xy.m_y * player_ext, top_z );
					return;
				}
				break;
			}

			if ( !is_surf_normal( tr.m_plane.m_normal ) ) {
				if ( !seen_surf && s <= 10.f )
					continue;
				break;
			}

			const c_vector hn = horiz_unit( tr.m_plane.m_normal );
			if ( hn.m_x * base_nxy.m_x + hn.m_y * base_nxy.m_y < 0.85f ) {
				if ( !seen_surf && s <= 10.f )
					continue;
				break;
			}

			seen_surf = true;
			s_surf    = s;
			cur_z     = tr.m_end.m_z;
			best_pt   = tr.m_end;
			best_n    = tr.m_plane.m_normal;
		}

		out.found        = true;
		out.has_flat_top = false;
		out.n            = best_n;
		out.n_xy         = horiz_unit( best_n );
		out.lip_pos      = best_pt;
		out.top_z        = best_pt.m_z;
		out.lip_d        = best_pt.m_x * out.n_xy.m_x + best_pt.m_y * out.n_xy.m_y;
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

	bool prop_exists_at( ls_filter_t& filter, const surf_surface_t& sf, const c_vector& xy )
	{
		if ( !sf.found )
			return false;
		const c_vector tang( -sf.n_xy.m_y, sf.n_xy.m_x, 0.f );
		const float along_xy  = xy.m_x * tang.m_x + xy.m_y * tang.m_y;
		const float along_lip = sf.lip_pos.m_x * tang.m_x + sf.lip_pos.m_y * tang.m_y;
		const float ds        = along_xy - along_lip;

		const auto probe_pt = [ & ]( const float d_tang, const float d_out ) {
			const c_vector chk( sf.lip_pos.m_x + tang.m_x * ( ds + d_tang ) + sf.n_xy.m_x * d_out,
			                    sf.lip_pos.m_y + tang.m_y * ( ds + d_tang ) + sf.n_xy.m_y * d_out, sf.top_z );
			trace_t tr{ };
			ray_t ray( c_vector( chk.m_x, chk.m_y, chk.m_z + 4.f ), c_vector( chk.m_x, chk.m_y, chk.m_z - 28.f ) );
			g_interfaces.m_engine_trace->trace_ray( ray, mask_playersolid, &filter, &tr );
			if ( tr.m_start_solid || tr.m_fraction >= 1.f || botox_is_ladder_trace( tr ) || !is_surf_normal( tr.m_plane.m_normal ) )
				return false;
			const c_vector hn = horiz_unit( tr.m_plane.m_normal );
			return hn.m_x * sf.n_xy.m_x + hn.m_y * sf.n_xy.m_y >= 0.85f;
		};

		return probe_pt( 0.f, 4.f ) || probe_pt( 0.f, 7.f ) || probe_pt( 0.f, 2.f ) ||
		       probe_pt( 8.f, 4.f ) || probe_pt( -8.f, 4.f );
	}

	bool arrival_prop_ok( ls_filter_t& filter, const surf_surface_t& sf, const c_vector& o0, const c_vector& v0,
	                      const float half_h, const float pin, const float dt )
	{
		if ( !sf.found )
			return false;
		if ( o0.m_z <= sf.top_z + 4.f )
			return prop_exists_at( filter, sf, o0 );
		int k    = -1;
		float f0 = 0.f;
		if ( !crossing_ticks( sf.top_z, o0.m_z, v0.m_z, half_h, pin, dt, k, f0 ) )
			return false;
		const float ta = ( static_cast< float >( k ) + std::clamp( f0, 0.f, 1.f ) ) * dt;
		const c_vector arr( o0.m_x + v0.m_x * ta, o0.m_y + v0.m_y * ta, o0.m_z );
		if ( prop_exists_at( filter, sf, arr ) )
			return true;
		return k <= 1 && prop_exists_at( filter, sf, o0 );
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
		const float half_h  = maxs.m_z * 0.5f;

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

		/* 2. Full ballistic parabola scan — handles drops from ANY jump or roof height up to 120 ticks. */
		const c_vector wide_mins( mins.m_x - 18.f, mins.m_y - 18.f, mins.m_z );
		const c_vector wide_maxs( maxs.m_x + 18.f, maxs.m_y + 18.f, maxs.m_z );

		c_vector p             = o0;
		c_vector v             = v0;
		constexpr int k_seg    = 4;
		constexpr int k_max_t  = 120;
		bool blocked_flat_void = false;

		for ( int t = 0; t < k_max_t; t += k_seg ) {
			const float seg_t = static_cast< float >( k_seg ) * dt;
			const c_vector next( p.m_x + v.m_x * seg_t, p.m_y + v.m_y * seg_t, p.m_z + v.m_z * seg_t - 0.5f * grav * seg_t * seg_t );
			v.m_z -= grav * seg_t;

			trace_t tr{ };
			c_vector used_mins = wide_mins;
			c_vector used_maxs = wide_maxs;
			ray_t wide_ray( p, next, wide_mins, wide_maxs );
			g_interfaces.m_engine_trace->trace_ray( wide_ray, mask_playersolid, &filter, &tr );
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
					     arrival_prop_ok( filter, out, o0, v0, half_h, pin, dt ) ) {
						out.hit_tick = hit_t;
						return out;
					}
					out = surf_surface_t{ };
				} else if ( tr.m_plane.m_normal.m_z >= k_surf_nz_max ) {
					if ( probe_flank_around_flat( filter, tr.m_end, mins, maxs, out ) &&
					     std::fabsf( out.top_z - tr.m_end.m_z ) <= 12.f &&
					     std::fabsf( lip_gap( out, o0, mins, maxs ) ) <= range &&
					     arrival_prop_ok( filter, out, o0, v0, half_h, pin, dt ) ) {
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
				     arrival_prop_ok( filter, out, o0, v0, half_h, pin, dt ) ) {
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
		     arrival_prop_ok( filter, s_mem_lip, o0, v0, half_h, pin, dt ) ) {
			const c_vector tang( -s_mem_lip.n_xy.m_y, s_mem_lip.n_xy.m_x, 0.f );
			const float along_o   = o0.m_x * tang.m_x + o0.m_y * tang.m_y;
			const float along_lip = s_mem_lip.lip_pos.m_x * tang.m_x + s_mem_lip.lip_pos.m_y * tang.m_y;
			const float ds        = along_o - along_lip;
			out                   = s_mem_lip;
			out.lip_pos           = c_vector( s_mem_lip.lip_pos.m_x + tang.m_x * ds, s_mem_lip.lip_pos.m_y + tang.m_y * ds, s_mem_lip.top_z );
			const float d         = std::max( 0.f, o0.m_z - out.top_z );
			const float vd        = std::max( 0.f, -v0.m_z );
			const float t         = ( -vd + std::sqrtf( vd * vd + 2.f * grav * d ) ) / std::max( grav, 1.f );
			out.hit_tick          = std::max( 1, static_cast< int >( t / std::max( dt, 1e-4f ) ) );
			return out;
		}

		return out;
	}

	c_vector pick_forward_tangent( const c_vector& n_xy, const c_vector& v0, const float view_yaw, const float user_fwd, const float user_side )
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

		if ( std::fabsf( user_fwd ) > 10.f || std::fabsf( user_side ) > 10.f ) {
			const float wx = user_fwd * std::cosf( vr ) + user_side * std::sinf( vr );
			const float wy = user_fwd * std::sinf( vr ) - user_side * std::cosf( vr );
			const float wl = std::sqrtf( wx * wx + wy * wy );
			if ( wl > 1.f ) {
				const float d = t.m_x * ( wx / wl ) + t.m_y * ( wy / wl );
				if ( std::fabsf( d ) > 0.35f ) {
					dot    = d;
					picked = true;
				}
			}
		}

		if ( !picked ) {
			const float vd = t.m_x * v0.m_x + t.m_y * v0.m_y;
			if ( std::fabsf( vd ) > 30.f ) {
				dot    = vd;
				picked = true;
			}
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
			local->get_tick_base( )         = base_tick + tick_offset;
			g_prediction.m_bounds_max_speed = bounds;
			g_prediction.begin( local, &probe, false, lean );
			g_prediction.end( local );
			bounds                          = g_prediction.m_last_max_speed;
			g_prediction.m_bounds_max_speed = 0.f;
		}
	};

	template < typename RestoreFn >
	bool find_lip_pin( sim_runner_t& runner, const c_user_cmd* live_cmd, const surf_surface_t& sf, const c_vector& tangent,
	                   const c_vector& mins, const c_vector& maxs, const float pin, const float raw_yaw, const float k_acc,
	                   const float max_spd, const bool duck, const RestoreFn& restore_fn, const int tick_offset,
	                   int& sims_used, const int sim_cap, bool& out_exact_pin, c_user_cmd& out_cmd, float& out_vz )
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
			if ( rv.m_z >= pin - 25.f && rv.m_z <= 35.f && ro.m_z >= sf.top_z - 2.5f &&
			     ( rv.m_x != 0.f || rv.m_y != 0.f || vxy0 == 0.f ) )
				return 1;
			if ( ro.m_z >= sf.top_z - 0.1f && lip_gap( sf, ro, mins, maxs ) < 0.f )
				return 2;
			return 0;
		};

		const auto run_cmd = [ & ]( const float yaw, const float wish, c_user_cmd& probe, int& out_v, float& out_rvz ) -> bool {
			if ( sims_used >= sim_cap )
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
			const float base_speed = runner.local->get_velocity( ).length_2d( );
			out_exact_pin = true;
			out_cmd       = base_probe;
			out_vz        = base_vz;
			if ( sims_used < sim_cap ) {
				float ws_yaw = 0.f, ws_wish = 0.f;
				if ( make_wallstrafe_move( sf, tangent, s_v, c_pin, duck, k_acc, max_spd, ws_yaw, ws_wish ) ) {
					c_user_cmd ws_probe;
					int wv      = 0;
					float w_rvz = 0.f;
					if ( run_cmd( ws_yaw, ws_wish, ws_probe, wv, w_rvz ) && wv == 1 &&
					     runner.local->get_velocity( ).length_2d( ) >= base_speed ) {
						out_cmd = ws_probe;
						out_vz  = w_rvz;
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
		constexpr int sim_cap = 110;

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
			if ( !( fl & fl_onground ) && mt == e_move_types::move_type_walk && rv.m_z >= pin - 25.f && rv.m_z <= 35.f &&
			     ( rv.length_2d( ) > 0.f || v0.length_2d( ) == 0.f ) &&
			     ro.m_z >= sf.top_z - 2.5f && ro.m_z <= sf.top_z + 3.0f ) {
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

		/* Check the short unduck window on shallow crossings. */
		const auto try_silent_unduck_pin = [ & ]( ) -> bool {
			if ( !duck0 || !auto_crouch || !sf.has_flat_top )
				return false;
			runner.restore( );
			const float st0 = runner.local->get_stamina( );
			int ks          = -1;
			float fs = 0.f, zs = 0.f;
			if ( !crossing_ticks( sf.top_z, o0.m_z - 9.f, v0.m_z, 36.f, pin, dt, ks, fs, &zs ) ||
			     ( zs - sf.top_z ) <= 0.02f || ( zs - sf.top_z ) > 2.05f )
				return false;
			static constexpr float k_exit[ 4 ][ 2 ] = {
				{ 0.98f, 0.20f },
				{ 0.92f, 0.39f },
				{ 0.80f, 0.60f },
				{ 0.55f, 0.83f },
			};
			if ( ks == 0 && lip_gap( sf, o0, mins, maxs ) <= 0.05f ) {
				for ( const auto& d : k_exit ) {
					if ( sims_used >= sim_cap || budget.expired( ) )
						break;
					const float ox         = tangent.m_x * d[ 0 ] + sf.n_xy.m_x * d[ 1 ];
					const float oy         = tangent.m_y * d[ 0 ] + sf.n_xy.m_y * d[ 1 ];
					const float p_yaw      = rad2deg( std::atan2f( oy, ox ) );
					c_user_cmd probe       = *live_cmd;
					probe.m_view_point.m_y = raw_yaw;
					set_world_move( &probe, p_yaw, k_wish_max, false );
					runner.restore( );
					runner.step( probe, 0, true );
					++sims_used;
					const int fl      = runner.local->get_flags( );
					const int mt      = runner.local->get_move_type( );
					const c_vector ro = runner.local->get_abs_origin( );
					const c_vector rv = runner.local->get_velocity( );
					if ( !( fl & fl_onground ) && mt == e_move_types::move_type_walk &&
					     rv.m_z >= pin - 12.f && rv.m_z <= 15.f &&
					     ro.m_z >= sf.top_z - 0.5f && ro.m_z <= sf.top_z + 2.5f &&
					     runner.local->get_stamina( ) <= st0 + 1.f ) {
						out_cmd    = probe;
						out_pinned = true;
						out_end_vz = rv.m_z;
						runner.restore( );
						return true;
					}
				}
			} else if ( ks == 1 ) {
				const float g0 = lip_gap( sf, o0, mins, maxs );
				for ( const float gt : { -0.04f, -0.10f, -0.22f, -0.40f } ) {
					if ( sims_used >= sim_cap - 4 || budget.expired( ) )
						break;
					const float want_cl = ( g0 - gt ) / dt;
					float p1_yaw = 0.f, p1_wish = 0.f;
					make_wallstrafe_move( sf, tangent, v0, want_cl, true, k_acc, max_spd, p1_yaw, p1_wish );
					c_user_cmd p1       = *live_cmd;
					p1.m_view_point.m_y = raw_yaw;
					set_world_move( &p1, p1_yaw, p1_wish, true );
					runner.restore( );
					runner.step( p1, 0, true );
					++sims_used;
					const int fl1   = runner.local->get_flags( );
					const int mt1   = runner.local->get_move_type( );
					const float v1z = runner.local->get_velocity( ).m_z;
					if ( ( fl1 & fl_onground ) || mt1 != e_move_types::move_type_walk || !( fl1 & fl_ducking ) )
						continue;
					if ( !g_prediction.snapshot_save( 0 ) )
						continue;
					const float saved_bounds = runner.bounds;
					for ( const auto& d : k_exit ) {
						if ( sims_used >= sim_cap || budget.expired( ) )
							break;
						runner.restore( );
						g_prediction.snapshot_load( 0 );
						runner.bounds          = saved_bounds;
						const float ox         = tangent.m_x * d[ 0 ] + sf.n_xy.m_x * d[ 1 ];
						const float oy         = tangent.m_y * d[ 0 ] + sf.n_xy.m_y * d[ 1 ];
						const float p2_yaw     = rad2deg( std::atan2f( oy, ox ) );
						c_user_cmd p2          = *live_cmd;
						p2.m_view_point.m_y    = raw_yaw;
						set_world_move( &p2, p2_yaw, k_wish_max, false );
						runner.step( p2, 1, true );
						++sims_used;
						const int fl2     = runner.local->get_flags( );
						const int mt2     = runner.local->get_move_type( );
						const c_vector o2 = runner.local->get_abs_origin( );
						const c_vector v2 = runner.local->get_velocity( );
						if ( !( fl2 & fl_onground ) && mt2 == e_move_types::move_type_walk &&
						     v2.m_z >= pin - 12.f && v2.m_z <= 15.f &&
						     o2.m_z >= sf.top_z - 0.5f && o2.m_z <= sf.top_z + 2.5f &&
						     runner.local->get_stamina( ) <= st0 + 1.f ) {
							s_next_pin.cmd  = live_cmd->m_command_number + 1;
							s_next_pin.yaw  = p2_yaw;
							s_next_pin.wish = k_wish_max;
							s_next_pin.duck = false;
							out_cmd         = p1;
							out_pinned      = false;
							out_end_vz      = v1z;
							runner.restore( );
							return true;
						}
					}
				}
			}
			return false;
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
				                    root_restore, 0, sims_used, sim_cap, exact, candidate, vz ) )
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
				if ( try_silent_unduck_pin( ) )
					return true;
				try_stance( !duck0 );
			}
			runner.restore( );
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
					if ( ( fl1 & fl_onground ) || mt1 != e_move_types::move_type_walk )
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
					                   snap_restore, 1, sims_used, sim_cap, p2_exact, p2, p2_vz ) &&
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
			if ( try_silent_unduck_pin( ) )
				return true;
			if ( try_arrive_stance( duck0 ) )
				return true;
			if ( auto_crouch && !budget.expired( ) && try_arrive_stance( !duck0 ) )
				return true;

			// Stepping onto the top invokes ground friction. Keep excess speed
			// airborne and leave the ground recovery for slower approaches.
			if ( v0.length_2d( ) <= max_spd && sf.has_flat_top && ( zc - sf.top_z ) <= 2.05f && v0.m_z > -420.f ) {
				const float auth0     = k_acc * max_spd * ( duck0 ? k_duck_crop : 1.f );
				const float cl_lim_lo = c0 - auth0;
				const float cl_lim_hi = std::max( c0, std::min( c0 + auth0, 30.f ) );
				const float want_edge = std::clamp( ( g0 - ( -0.08f ) ) / dt, cl_lim_lo, cl_lim_hi );

				float ey = 0.f, ew = 0.f;
				make_wallstrafe_move( sf, tangent, v0, want_edge, duck0, k_acc, max_spd, ey, ew );
				c_user_cmd sp       = *live_cmd;
				sp.m_view_point.m_y = raw_yaw;
				set_world_move( &sp, ey, ew, duck0 );
				runner.restore( );
				runner.step( sp, 0, true );
				if ( ( runner.local->get_flags( ) & fl_onground ) && runner.local->get_move_type( ) == e_move_types::move_type_walk &&
				     runner.local->get_abs_origin( ).m_z >= sf.top_z - 0.5f ) {
					s_dead_step.until_cmd = live_cmd->m_command_number + 1;
					s_dead_step.sf        = sf;
					s_dead_step.tangent   = tangent;
					out_cmd               = sp;
					out_pinned            = false;
					out_end_vz            = runner.local->get_velocity( ).m_z;
					runner.restore( );
					return true;
				}
				press_closing( sf, c0, want_edge, duck0, k_acc, ey, ew );
				set_world_move( &sp, ey, ew, duck0 );
				runner.restore( );
				runner.step( sp, 0, true );
				if ( ( runner.local->get_flags( ) & fl_onground ) && runner.local->get_move_type( ) == e_move_types::move_type_walk &&
				     runner.local->get_abs_origin( ).m_z >= sf.top_z - 0.5f ) {
					s_dead_step.until_cmd = live_cmd->m_command_number + 1;
					s_dead_step.sf        = sf;
					s_dead_step.tangent   = tangent;
					out_cmd               = sp;
					out_pinned            = false;
					out_end_vz            = runner.local->get_velocity( ).m_z;
					runner.restore( );
					return true;
				}
			}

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
		if ( k_cross >= 2 && try_silent_unduck_pin( ) )
			return true;

		/* k_cross >= 2 (or fallback from k_cross == 1): guide onto lip standoff with delta-strafe & wall-strafe */
		bool duck = duck0;
		if ( auto_crouch && sf.has_flat_top && k_cross >= 2 && ( zc - sf.top_z ) <= 2.05f ) {
			const float flip_z = o0.m_z + ( duck0 ? -9.f : 9.f );
			const float f_off  = duck0 ? 36.f : 27.f;
			int kf             = -1;
			float ff = 0.f, zf = 0.f;
			if ( crossing_ticks( sf.top_z, flip_z, v0.m_z, f_off, pin, dt, kf, ff, &zf ) && kf >= 2 && zf - sf.top_z > 2.05f )
				duck = !duck0;
			else if ( !duck0 && ( zc - sf.top_z ) > 0.02f )
				duck = true; /* arm silent unduck-pin for double dead-phase (e.g. fresh 1st jump from z0 == top_z) */
		}

		const float g      = lip_gap( sf, o0, mins, maxs );
		const float c0     = closing_vel( sf, v0 );
		const float vxy    = v0.length_2d( );
		const float auth   = k_acc * max_spd * ( duck ? k_duck_crop : 1.f );
		const float hs     = ( k_cross <= 2 ) ? 0.08f : 0.02f;
		const float lim_lo = c0 - auth;
		const float lim_hi = std::max( c0, std::min( c0 + auth, 30.f ) );

		/* Reachability guard: never align in empty air when the lip cannot be reached during this fall. */
		const float max_lat = std::max( 30.f, std::min( vxy, std::fabsf( c0 ) + 30.f * static_cast< float >( k_cross ) ) );
		if ( g > max_lat * static_cast< float >( k_cross ) * dt + 24.f ) {
			runner.restore( );
			return false;
		}

		ls_guide_t gd = ( g > 0.f )
		                    ? ls_guide( g - hs, g, -hs, c0, vxy, k_cross, auth, 15.f, 256.f, true, dt )
		                    : ls_guide( hs - g, 0.f, -1e9f, -c0, vxy, k_cross, auth, 15.f, 256.f, true, dt );
		if ( g <= 0.f )
			gd.v = -gd.v;
		if ( g > 0.f && gd.act == 'F' )
			gd = ls_late( g - hs, c0, vxy, k_cross, auth, 15.f, dt );

		float yaw = 0.f, wish = 0.f;
		float want_cl         = c0;
		const float time_left = std::max( 1, k_cross - 1 ) * dt;
		const float need_cl   = ( g - hs ) / time_left;

		if ( gd.act == 'D' ) {
			turn_closing( sf, v0, gd.v, duck, k_acc, yaw, wish );
			want_cl = std::clamp( c0 + gd.v, lim_lo, lim_hi );
		} else if ( gd.act == 'L' && gd.v > lim_hi ) {
			turn_closing( sf, v0, gd.v - c0, duck, k_acc, yaw, wish );
			want_cl = std::clamp( gd.v, lim_lo, lim_hi );
		} else if ( gd.act == 'F' && g > 0.f && need_cl > lim_hi && vxy > 50.f ) {
			turn_closing( sf, v0, std::min( 30.f, need_cl - c0 ), duck, k_acc, yaw, wish );
			want_cl = lim_hi;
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

		/* Fallback to pure normal press if turn/wallstrafe touched a flat lip early */
		press_closing( sf, c0, want_cl, duck, k_acc, yaw, wish );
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

		runner.restore( );
		return false;
	}

	bool solve_surf_ride( sim_runner_t& runner, const c_user_cmd* live_cmd, const surf_surface_t& sf, const c_vector& tangent,
	                      const float pin, const float raw_yaw, const float k_acc, const float max_spd, const bool auto_crouch,
	                      c_user_cmd& out_cmd, bool& out_pinned, float& out_end_vz )
	{
		n_tick::c_sim_budget budget;
		budget.start( 0.65f, 0.f, n_tick::search_ls, 1.f, true );

		const c_vector o0    = g_prediction.backup_data.m_origin;
		const c_vector v0    = g_prediction.backup_data.m_velocity;
		const bool duck0     = ( g_prediction.backup_data.m_flags & fl_ducking ) != 0;
		const float c0         = closing_vel( sf, v0 );
		const float fwd0       = v0.m_x * tangent.m_x + v0.m_y * tangent.m_y;
		const float tang_yaw   = rad2deg( std::atan2f( tangent.m_y, tangent.m_x ) );
		const float into_cross = tangent.m_x * ( -sf.n_xy.m_y ) - tangent.m_y * ( -sf.n_xy.m_x );
		const float into_sign  = ( into_cross >= 0.f ) ? 1.f : -1.f;
		const bool need_climb  = o0.m_z < sf.top_z - 0.55f;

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

			const float targets[ 5 ] = {
				std::min( c1 + auth1, 30.f ),
				24.f,
				c1,
				0.f,
				c1 - auth1,
			};

			int qual         = 0;
			const int n_try  = ( fwd1 > 40.f ) ? 8 : 5;
			for ( int i = 0; i < n_try && !budget.expired( ); ++i ) {
				float yaw = raw_yaw, wish = 0.f;
				if ( fwd1 > 40.f ) {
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
				if ( v2.m_z >= pin - 1.5f && v2.m_z <= 35.f && p2.m_z >= std::min( s1_z - 0.12f, sf.top_z - 0.65f ) )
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
			                 p1.m_z >= sf.top_z - 0.60f &&
			                 ( !need_climb || p1.m_z >= o0.m_z ) );
			s.pin_ok     = s.crest_lock || ( v1.m_z >= pin - 5.5f && v1.m_z <= 35.f && p1.m_z >= o0.m_z - 0.30f );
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

	if ( armed && ( g_prediction.backup_data.m_flags & fl_onground ) &&
	     g_prediction.backup_data.m_move_type == e_move_types::move_type_walk && !g_air_stuck_owns_cmd &&
	     s_dead_step.until_cmd == cmd->m_command_number && s_dead_step.sf.found ) {
		auto* const col_g = g_ctx.m_local->get_collideable( );
		const c_vector og = g_prediction.backup_data.m_origin;
		if ( col_g && std::fabsf( og.m_z - s_dead_step.sf.top_z ) <= 2.5f &&
		     std::fabsf( lip_gap( s_dead_step.sf, og, col_g->get_obb_mins( ), col_g->get_obb_maxs( ) ) ) <= 6.f ) {
			const float g_lip     = lip_gap( s_dead_step.sf, og, col_g->get_obb_mins( ), col_g->get_obb_maxs( ) );
			const float raw_yaw_g = g_ctx.old_view_point.m_y;
			const c_vector& tg    = s_dead_step.tangent;
			const c_vector& nx    = s_dead_step.sf.n_xy;
			const float f_t       = ( g_lip < -0.5f ) ? 0.92f : 0.985f;
			const float f_n       = ( g_lip < -0.5f ) ? 0.39f : 0.17f;
			const float ox        = tg.m_x * f_t + nx.m_x * f_n;
			const float oy        = tg.m_y * f_t + nx.m_y * f_n;
			c_user_cmd step_cmd   = *cmd;
			step_cmd.m_view_point.m_y = raw_yaw_g;
			set_world_move( &step_cmd, rad2deg( std::atan2f( oy, ox ) ), k_wish_max, false );
			cmd->m_forward_move = step_cmd.m_forward_move;
			cmd->m_side_move    = step_cmd.m_side_move;
			cmd->m_buttons      = ( cmd->m_buttons & ~( in_forward | in_back | in_moveleft | in_moveright | in_duck | in_speed | in_jump ) );
			s_mem_lip           = s_dead_step.sf;
			g_les_surf_owns     = true;
			g_les_surf_pinned   = false;
			s_ls_sent.cmd       = cmd->m_command_number;
			s_ls_sent.buttons   = cmd->m_buttons;
			s_ls_sent.yaw       = raw_yaw_g;
			s_ls_sent.fwd       = cmd->m_forward_move;
			s_ls_sent.side      = cmd->m_side_move;
			return;
		}
	}

	if ( !armed || ( g_prediction.backup_data.m_flags & fl_onground ) ||
	     g_prediction.backup_data.m_move_type != e_move_types::move_type_walk || g_air_stuck_owns_cmd ) {
		if ( armed )
			ls_lost( ( g_prediction.backup_data.m_flags & fl_onground ) ? "touched ground (fl_onground)" : "movetype/air-stuck",
			         g_prediction.backup_data.m_origin.m_z, g_prediction.backup_data.m_velocity.m_z );
		else
			s_ls_state = 0;
		s_mem_lip = surf_surface_t{ };
		clear_pin_plan( );
		clear_dead_step( );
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
		const c_vector tang( -s_mem_lip.n_xy.m_y, s_mem_lip.n_xy.m_x, 0.f );
		const float ds = ( o0.m_x - s_mem_lip.lip_pos.m_x ) * tang.m_x + ( o0.m_y - s_mem_lip.lip_pos.m_y ) * tang.m_y;
		sf             = s_mem_lip;
		sf.lip_pos     = c_vector( s_mem_lip.lip_pos.m_x + tang.m_x * ds, s_mem_lip.lip_pos.m_y + tang.m_y * ds, s_mem_lip.top_z );
		sf.touching    = keep_touch;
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

	const float raw_yaw    = g_ctx.old_view_point.m_y;
	const c_vector tangent = pick_forward_tangent( sf.n_xy, v0, raw_yaw, m_user_forward_move_raw, m_user_side_move_raw );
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

	if ( catch_phase ) {
		took = solve_lip_catch( runner, cmd, sf, tangent, mins, maxs, pin, raw_yaw, k_acc, max_spd,
		                        auto_crouch, k_cross, zc, chosen, pinned, end_vz );
		if ( !took && planned && !has_cross )
			took = solve_surf_ride( runner, cmd, sf, tangent, pin, raw_yaw, k_acc, max_spd, auto_crouch, chosen, pinned, end_vz );
	} else {
		clear_pin_plan( );
		took = solve_surf_ride( runner, cmd, sf, tangent, pin, raw_yaw, k_acc, max_spd, auto_crouch, chosen, pinned, end_vz );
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
			took = true;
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
			botox_dbg_log( "LSURF: %s pin=%d touch=%d flat=%d kc=%d nz=%.2f top=%.1f z=%.1f vz=%.1f->%.1f",
			               catch_mode ? "catch" : "ride", pinned ? 1 : 0, sf.touching ? 1 : 0,
			               sf.has_flat_top ? 1 : 0, k_cross, sf.n.m_z, sf.top_z, o0.m_z, v0.m_z, end_vz );
		}
	}

	cmd->m_forward_move = chosen.m_forward_move;
	cmd->m_side_move    = chosen.m_side_move;
	cmd->m_buttons      = ( cmd->m_buttons & ~( in_forward | in_back | in_moveleft | in_moveright | in_duck | in_speed ) ) |
	                 ( chosen.m_buttons & ( in_forward | in_back | in_moveleft | in_moveright | in_duck ) );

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
			std::snprintf( label, sizeof( label ), "lsurf %s nz=%.2f vz=%.1f", mode, s_viz.nz, s_viz.end_vz );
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
