#include "aimbot.h"
#include "../../game/sdk/includes/includes.h"
#include "../../globals/includes/includes.h"
#include "../../utilities/input/input.h"
#include "../auto_wall/auto_wall.h"
#include "../entity_cache/entity_cache.h"
#include "../misc/misc.h"
#include "../movement/edge_skip.h"
#include "../movement/edgebug.h"
#include "../movement/movement_recorder.h"
#include "../prediction/prediction.h"
#include "../web/websurface.h"
#include "backstab_core.h"
#include "lumia_aim_logic.h"
#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <vector>

extern void botox_dbg_log( const char* fmt, ... );

namespace
{
    struct smoothing_state_t {
        unsigned target=0,weapon=0;int command=-1,hitbox=-1;
        c_angle input{},aim{};bool silent=false,settled=false;
    } s_lumia_smoothing;
	const char* g_dbg_gate = nullptr;
	float g_dbg_best = -2.f, g_dbg_need = -2.f;
	int g_dbg_gated  = 0;
	int g_dbg_players = 0, g_dbg_valid = 0, g_dbg_immune = 0, g_dbg_nobones = 0, g_dbg_void = 0;

	void dbg_gate( const char* gate )
	{
		if ( gate == g_dbg_gate )
			return;

		g_dbg_gate = gate;

		if ( !g_ctx.m_local )
			return;

		const c_angle punch = g_ctx.m_local->get_punch( );

		botox_dbg_log( "AIM: gate=%s ns=%d air=%d shots=%d best=%.3f need=%.3f punch=%.1f/%.1f pl=%d ok=%d imm=%d nob=%d void=%d", gate,
		                   ( int )GET_VARIABLE( g_variables.m_nospread_enable, bool ), ( int )!( g_ctx.m_local->get_flags( ) & e_flags::fl_onground ),
		                   g_ctx.m_local->get_shots_fired( ), g_dbg_best, g_dbg_need, punch.m_x, punch.m_y, g_dbg_players, g_dbg_valid,
		                   g_dbg_immune, g_dbg_nobones, g_dbg_void );
	}

	struct aim_settings_t {
		float m_fov = 0.f, m_smooth = 1.f, m_rcs = 0.f;
	};

	struct class_vars_t {
		std::uint32_t m_override = 0, m_fov = 0, m_smooth = 0, m_rcs = 0, m_hitboxes = 0, m_lethal = 0;
		bool m_sniper = false;
	};

	/* e_aim_config of a weapon, general = no class */
	int weapon_group( const short id )
	{
		switch ( id ) {
		case weapon_glock:
		case weapon_elite:
		case weapon_p250:
		case weapon_tec9:
		case weapon_cz75a:
		case weapon_usp_silencer:
		case weapon_hkp2000:
		case weapon_fiveseven:
			return aim_config_pistol;
		case weapon_deagle:
		case weapon_revolver:
			return aim_config_heavy_pistol;
		case weapon_mac10:
		case weapon_mp7:
		case weapon_ump45:
		case weapon_p90:
		case weapon_bizon:
		case weapon_mp9:
		case weapon_mp5sd:
			return aim_config_smg;
		case weapon_ak47:
		case weapon_aug:
		case weapon_famas:
		case weapon_galilar:
		case weapon_m4a1:
		case weapon_m4a1_silencer:
		case weapon_sg556:
			return aim_config_rifle;
		case weapon_awp:
		case weapon_g3sg1:
		case weapon_scar20:
			return aim_config_sniper;
		case weapon_ssg08:
			return aim_config_scout;
		case weapon_nova:
		case weapon_xm1014:
		case weapon_sawedoff:
		case weapon_m249:
		case weapon_negev:
		case weapon_mag7:
			return aim_config_heavy;
		default:
			return aim_config_general;
		}
	}

	const class_vars_t* weapon_class_vars( const short id )
	{
		static const class_vars_t vars[ aim_config_max ] = {
			{ },
			{ g_variables.m_aimbot_pistol_override, g_variables.m_aimbot_pistol_fov, g_variables.m_aimbot_pistol_smooth, g_variables.m_aimbot_pistol_rcs,
			  g_variables.m_aimbot_pistol_hitboxes, g_variables.m_aimbot_pistol_lethal_body },
			{ g_variables.m_aimbot_heavy_pistol_override, g_variables.m_aimbot_heavy_pistol_fov, g_variables.m_aimbot_heavy_pistol_smooth,
			  g_variables.m_aimbot_heavy_pistol_rcs, g_variables.m_aimbot_heavy_pistol_hitboxes, g_variables.m_aimbot_heavy_pistol_lethal_body },
			{ g_variables.m_aimbot_rifle_override, g_variables.m_aimbot_rifle_fov, g_variables.m_aimbot_rifle_smooth, g_variables.m_aimbot_rifle_rcs,
			  g_variables.m_aimbot_rifle_hitboxes, g_variables.m_aimbot_rifle_lethal_body },
			{ g_variables.m_aimbot_smg_override, g_variables.m_aimbot_smg_fov, g_variables.m_aimbot_smg_smooth, g_variables.m_aimbot_smg_rcs,
			  g_variables.m_aimbot_smg_hitboxes, g_variables.m_aimbot_smg_lethal_body },
			{ g_variables.m_aimbot_sniper_override, g_variables.m_aimbot_sniper_fov, g_variables.m_aimbot_sniper_smooth, g_variables.m_aimbot_sniper_rcs,
			  g_variables.m_aimbot_sniper_hitboxes, g_variables.m_aimbot_sniper_lethal_body, true },
			{ g_variables.m_aimbot_scout_override, g_variables.m_aimbot_scout_fov, g_variables.m_aimbot_scout_smooth, g_variables.m_aimbot_scout_rcs,
			  g_variables.m_aimbot_scout_hitboxes, g_variables.m_aimbot_scout_lethal_body, true },
			{ g_variables.m_aimbot_heavy_override, g_variables.m_aimbot_heavy_fov, g_variables.m_aimbot_heavy_smooth, g_variables.m_aimbot_heavy_rcs,
			  g_variables.m_aimbot_heavy_hitboxes, g_variables.m_aimbot_heavy_lethal_body },
		};

		const int group = weapon_group( id );
		return group != aim_config_general ? &vars[ group ] : nullptr;
	}

	/* trigger config slot: weapon class when it overrides general, else general */
	int trigger_config( const short id )
	{
		const int group = weapon_group( id );
		return group != aim_config_general && GET_VARIABLE( g_variables.m_triggerbot_override, std::vector< bool > )[ group ] ? group : aim_config_general;
	}

	bool trig_bool( const std::uint32_t variable, const int config )
	{
		return GET_VARIABLE( variable, std::vector< bool > )[ config ];
	}

	int trig_int( const std::uint32_t variable, const int config )
	{
		return GET_VARIABLE( variable, std::vector< int > )[ config ];
	}

	float scale_fov_with_scope( const float fov_degrees )
	{
		if ( fov_degrees <= 0.f || !GET_VARIABLE( g_variables.m_aimbot_scope_fov_scale, bool ) || !g_ctx.m_local )
			return fov_degrees;

		const int default_fov = g_ctx.m_local->get_default_fov( );
		const float base      = default_fov > 0 ? static_cast< float >( default_fov ) : 90.f;
		const float view      = static_cast< float >( g_ctx.m_local->get_zoom_fov( ) );

		if ( view <= 0.f || view >= base )
			return fov_degrees;

		const float ratio = std::tanf( deg2rad( view * 0.5f ) ) / std::tanf( deg2rad( base * 0.5f ) );

		return rad2deg( std::atanf( std::tanf( deg2rad( std::min( fov_degrees, 89.f ) ) ) * ratio ) );
	}

	aim_settings_t weapon_settings( const class_vars_t* vars )
	{
		if ( !vars )
			return { 0.f, 1.f, 0.f };

		if ( GET_VARIABLE( vars->m_override, bool ) )
			return { scale_fov_with_scope( GET_VARIABLE( vars->m_fov, float ) ), GET_VARIABLE( vars->m_smooth, float ),
			         GET_VARIABLE( vars->m_rcs, float ) };

		return { scale_fov_with_scope( GET_VARIABLE( g_variables.m_aimbot_general_fov, float ) ),
		         GET_VARIABLE( g_variables.m_aimbot_general_smooth, float ), GET_VARIABLE( g_variables.m_aimbot_general_rcs, float ) };
	}

	struct hitbox_list_t {
		int m_boxes[ 16 ] = { };
		int m_count       = 0;

		void add( const int box )
		{
			if ( m_count < 16 )
				m_boxes[ m_count++ ] = box;
		}

		const int* begin( ) const { return m_boxes; }
		const int* end( ) const { return m_boxes + m_count; }
	};

	hitbox_list_t enabled_hitboxes( const class_vars_t* vars )
	{
		std::uint32_t groups_var = g_variables.m_aimbot_hitboxes;

		if ( vars && GET_VARIABLE( vars->m_override, bool ) )
			groups_var = vars->m_hitboxes;

		const auto& groups = GET_VARIABLE( groups_var, std::vector< bool > );

		hitbox_list_t out{ };

		const auto add = [ & ]( const int group, const std::initializer_list< int > boxes ) {
			if ( group < static_cast< int >( groups.size( ) ) && groups[ group ] ) {
				for ( const int box : boxes )
					out.add( box );
			}
		};

		add( aim_hitbox_head, { hitbox_head } );
		add( aim_hitbox_neck, { hitbox_neck } );
		add( aim_hitbox_chest, { hitbox_chest } );
		add( aim_hitbox_stomach, { hitbox_stomach } );
		add( aim_hitbox_pelvis, { hitbox_pelvis } );
		add( aim_hitbox_arms, { hitbox_right_upper_arm, hitbox_left_upper_arm } );
		add( aim_hitbox_legs, { hitbox_right_thigh, hitbox_left_thigh } );

		/* never scan nothing */
		if ( out.m_count == 0 )
			out.add( hitbox_head );

		return out;
	}

	bool lethal_body( const class_vars_t* vars )
	{
		return GET_VARIABLE( vars && GET_VARIABLE( vars->m_override, bool ) ? vars->m_lethal : g_variables.m_aimbot_lethal_body, bool );
	}

	matrix3x4_t* live_bones( c_base_entity* entity )
	{
		auto& cached = entity->get_cached_bone_data( );

		return cached.count( ) > 0 ? cached.base( ) : nullptr;
	}

    bool lumia_live_bones(c_base_entity* entity,matrix3x4_t* bones) {
        if(!entity||!bones||!entity->get_model())return false;
        const auto* header=g_interfaces.m_model_info->get_studio_model(entity->get_model());
        if(!header||header->n_bones<1||header->n_bones>128)return false;
        return entity->setup_bones(bones,128,0x7FF00,g_interfaces.m_global_vars_base->m_current_time);
    }

	c_base_entity* firing_weapon( )
	{
		if ( !g_ctx.m_cmd || !g_ctx.m_local )
			return nullptr;

		const auto weapon = g_interfaces.m_client_entity_list->get< c_base_entity >( g_ctx.m_local->get_active_weapon_handle( ) );
		if ( !weapon )
			return nullptr;

		const short definition_index = weapon->get_item_definition_index( );

		const auto weapon_data = g_interfaces.m_weapon_system->get_weapon_data( definition_index );
		if ( !weapon_data || !weapon_data->is_gun( ) )
			return nullptr;

		int fire_buttons = in_attack;
		if ( definition_index == e_item_definition_index::weapon_revolver )
			fire_buttons |= in_second_attack;

		return ( g_ctx.m_cmd->m_buttons & fire_buttons ) ? weapon : nullptr;
	}

	float recoil_scale( )
	{
		static const auto convar = g_convars[ HASH_BT( "weapon_recoil_scale" ) ];

		return convar ? convar->get_float( ) : 2.f;
	}

    c_angle rcs_offset(const float class_rcs,const int burst_shots) {
        if(class_rcs<=0.f||!g_ctx.m_local||burst_shots<GET_VARIABLE(g_variables.m_aimbot_rcs_start,int))return {};
        const auto corrected=n_lumia_aim::apply_rcs({},class_rcs*GET_VARIABLE(g_variables.m_aimbot_rcs_pitch,float)/100.f,
            class_rcs*GET_VARIABLE(g_variables.m_aimbot_rcs_yaw,float)/100.f);
        return {-corrected.m_x,-corrected.m_y,0.f};
    }

	float rcs_unwind( const float applied, const float want, const float dt )
	{
		if ( std::fabsf( want ) >= std::fabsf( applied ) )
			return want;

		const float max_step = ( std::max )( std::fabsf( applied ) * ( 1.f - std::exp( -20.f * dt ) ), 20.f * dt );

		if ( std::fabsf( applied - want ) <= max_step )
			return want;

		return applied + ( want > applied ? max_step : -max_step );
	}

	struct fov_scorer_t {
		c_vector m_view_forward{ };
        c_angle m_view{};
		c_angle m_punch{ };
		bool m_has_punch  = false;
		float m_punch_tan = 0.f;

		void setup( const c_angle& view_point, const c_angle& punch )
		{
			m_view=view_point;
            g_math.angle_vectors( view_point, &m_view_forward );

			m_punch     = punch;
			m_has_punch = punch.m_x != 0.f || punch.m_y != 0.f || punch.m_z != 0.f;

			m_punch_tan = std::tanf( std::min( deg2rad( std::fabsf( punch.m_x ) + std::fabsf( punch.m_y ) ), deg2rad( 60.f ) ) );
		}

		float cosine( const c_vector& eye_position, const c_vector& point ) const
		{
			const c_vector delta = point - eye_position;

			c_vector forward = delta.normalized( );

			if ( m_has_punch ) {
				c_angle angle{ };
				g_math.vector_angles( delta, angle );
				angle.normalize( );
				angle -= m_punch;

				g_math.angle_vectors( angle, &forward );
			}

			return std::clamp( m_view_forward.dot_product( forward ), -1.f, 1.f );
		}

		static float cosine_of( const float fov_degrees ) { return fov_degrees >= 180.f ? -1.f : std::cosf( deg2rad( fov_degrees ) ); }
	};

	/* every hitbox fits in this ball around origin + k_body_center. deliberately oversized: the cull
	   must never cut a real candidate. */
	constexpr float k_body_center = 36.f;
	constexpr float k_body_radius = 72.f;

	float best_possible_cosine( const fov_scorer_t& scorer, const c_vector& eye_position, const c_vector& origin )
	{
		const c_vector delta = ( origin + c_vector( 0.f, 0.f, k_body_center ) ) - eye_position;

		const float distance_squared = delta.length_squared( );

		if ( distance_squared <= k_body_radius * k_body_radius )
			return 1.f;

		const float distance = std::sqrtf( distance_squared );

		const float sin_spread = std::min( ( k_body_radius + distance * scorer.m_punch_tan ) / distance, 1.f );
		if ( sin_spread >= 1.f )
			return 1.f;

		const float cos_center = std::clamp( scorer.m_view_forward.dot_product( delta / distance ), -1.f, 1.f );
		const float sin_center = std::sqrtf( 1.f - cos_center * cos_center );
		const float cos_spread = std::sqrtf( 1.f - sin_spread * sin_spread );

		if ( cos_center >= cos_spread )
			return 1.f;

		return cos_center * cos_spread + sin_center * sin_spread;
	}

	struct shortlist_t {
		static constexpr int k_max_boxes    = 16;
		static constexpr int k_keep_per_box = 3;
		static constexpr int k_max_entries  = k_max_boxes * k_keep_per_box;

		struct entry_t {
			float m_cosine                        = -2.f;
			n_lagcomp::impl_t::record_t* m_record = nullptr;
			c_vector m_position{ };
			int m_hitbox = 0;
		};

		entry_t m_entries[ k_max_entries ]{ };

		void clear( )
		{
			for ( auto& entry : m_entries )
				entry = { };
		}

		void add( const int slot, const float cosine, n_lagcomp::impl_t::record_t* record, const c_vector& position, const int hitbox )
		{
			entry_t* row = &m_entries[ slot * k_keep_per_box ];

			int i = k_keep_per_box - 1;
			if ( cosine <= row[ i ].m_cosine )
				return;

			for ( ; i > 0 && cosine > row[ i - 1 ].m_cosine; i-- )
				row[ i ] = row[ i - 1 ];

			row[ i ] = { cosine, record, position, hitbox };
		}

		int sorted( entry_t* out ) const
		{
			int count = 0;

			for ( const auto& entry : m_entries ) {
				if ( entry.m_cosine <= -2.f )
					continue;

				int i = count++;
				for ( ; i > 0 && entry.m_cosine > out[ i - 1 ].m_cosine; i-- )
					out[ i ] = out[ i - 1 ];

				out[ i ] = entry;
			}

			return count;
		}
	};

	/* record point: the live model is not there on the server, it must not count as "seen" */
	bool record_visible( c_base_entity* entity, const c_vector& position, const c_vector& eye_position )
	{
		c_game_trace trace;
		c_trace_filter filter( [ entity ]( c_base_entity* hit, int ) { return hit != g_ctx.m_local && hit != entity; } );
		ray_t ray( eye_position, position );

		g_interfaces.m_engine_trace->trace_ray( ray, mask_shot | contents_grate, &filter, &trace );

		return trace.m_fraction > 0.99f;
	}

	/* autowall: hitbox must take min damage (through walls too). else per-HITBOX line of sight
	   (can_see_matrix only traces the head) */
	bool passes_gate( c_base_entity* entity, const c_vector& position, const c_vector& eye_position, const bool record, const int hit_group )
	{
		if ( GET_VARIABLE( g_variables.m_aimbot_autowall, bool ) ) {
			fire_bullet_data_t data = { };
			const float damage = record ? g_auto_wall.get_record_damage( position, entity, hit_group ) : g_auto_wall.get_damage( position, &data );
			return damage >= static_cast< float >( GET_VARIABLE( g_variables.m_aimbot_min_damage, int ) );
		}

		if ( !record )
			return g_ctx.m_local->can_see_position( entity, position, eye_position );

		return record_visible( entity, position, eye_position );
	}

	/* hitbox centre vs the origin its matrix belongs to: standing head ~64 up, feet ~4, arms/lean < 30 sideways.
	   anything outside is a skeleton from somewhere else ( stale render cache, bad record ) */
	bool on_body( const c_vector& position, const c_vector& origin )
	{
		const c_vector offset = position - origin;
		return std::isfinite( offset.m_z ) && offset.m_z > -12.f && offset.m_z < 88.f && offset.length_2d( ) < 40.f;
	}

	void log_void( c_base_entity* entity, const bool record, const int hitbox, const c_vector& position, const c_vector& origin )
	{
		g_dbg_void++;

		/* 1/s, a stale skeleton trips every hitbox every cmd */
		static float last = -1.f;
		const float now   = g_interfaces.m_global_vars_base->m_real_time;
		if ( now >= last && now - last < 1.f )
			return;

		last = now;

		const c_vector offset = position - origin;
		botox_dbg_log( "AIM: void ent=%d rec=%d hb=%d off=%.0f/%.0f/%.0f dist2d=%.0f", entity->get_index( ), ( int )record, hitbox, offset.m_x,
		               offset.m_y, offset.m_z, offset.length_2d( ) );
	}

	constexpr float k_ray_range = 8192.f;

	/* run_backtrack: server bones are its own animstate, a centre ray this close to our record still counts */
	constexpr float k_bt_near_miss = 4.f;

	float ray_segment_distance_sq( const c_vector& eye, const c_vector& dir, const float range, const c_vector& a, const c_vector& b )
	{
		const c_vector axis   = b - a;
		const c_vector offset = eye - a;

		const float e = axis.length_squared( ), f = axis.dot_product( offset ), c = dir.dot_product( offset ), d = dir.dot_product( axis );

		float s = 0.f, t = 0.f;

		if ( e <= 1e-4f )
			s = std::clamp( -c, 0.f, range );
		else {
			const float denom = e - d * d;

			s = denom > 1e-4f ? std::clamp( ( d * f - c * e ) / denom, 0.f, range ) : 0.f;
			t = ( d * s + f ) / e;

			if ( t < 0.f ) {
				t = 0.f;
				s = std::clamp( -c, 0.f, range );
			} else if ( t > 1.f ) {
				t = 1.f;
				s = std::clamp( d - c, 0.f, range );
			}
		}

		return ( ( eye + dir * s ) - ( a + axis * t ) ).length_squared( );
	}

	/* bullet cone, tangent units. GetInaccuracy ( weapon_csbase.cpp:1258 ) by hand, the 482 vfunc logged -nan. turning term skipped */
	struct cone_t {
		float m_inaccuracy = 0.f, m_spread = 0.f;

		bool wide( ) const { return m_inaccuracy + m_spread > 0.002f; }
	};

	float air_spread_scale( )
	{
		return g_convars.float_or( HASH_BT( "weapon_air_spread_scale" ), 1.f );
	}

	/* vz term of GetInaccuracy in air: RemapVal( sqrt|vz|, sqrt( impulse ) / 4 -> apex, sqrt( impulse ) -> initial ), clamp [ 0, 2 initial ]
	   ( weapon_csbase.cpp:1262, retail adds apex as the low end ). smallest at the top of the jump */
	float air_inaccuracy( const c_weapon_data* data, const float vz )
	{
		const float scale     = air_spread_scale( );
		const float initial   = std::clamp( data->m_inaccuracy_jump_initial, 0.f, 1.f ) * scale;
		const float apex      = std::clamp( data->m_inaccuracy_jump_apex, 0.f, 1.f ) * scale;
		const float sqrt_jump = std::sqrt( std::max( g_convars.float_or( HASH_BT( "sv_jump_impulse" ), 301.993378f ), 1.f ) );
		const float t         = ( std::sqrt( std::fabs( vz ) ) - sqrt_jump * 0.25f ) / ( sqrt_jump * 0.75f );

		return std::clamp( apex + ( initial - apex ) * t, 0.f, 2.f * initial );
	}

	cone_t weapon_cone( c_base_entity* weapon )
	{
		if ( !weapon || !g_ctx.m_local )
			return { };

		const auto data = g_interfaces.m_weapon_system->get_weapon_data( weapon->get_item_definition_index( ) );
		if ( !data )
			return { };

		const int mode = std::clamp( weapon->get_weapon_mode( ), 0, 1 );

		if ( GET_VARIABLE( g_variables.m_nospread_enable, bool ) )
			return { 0.f, data->m_spread[ mode ] };

		const bool air = !( g_ctx.m_local->get_flags( ) & e_flags::fl_onground );

		/* ItemPostFrame's UpdateAccuracyPenalty ( weapon_csbase.cpp:3711 ) runs before the bullet, our prediction skips it:
		   the penalty jumps to its state floor at once ( takeoff tick = stand + jump ), decay ignored */
		const float floor = g_ctx.m_local->get_move_type( ) == move_type_ladder ? data->m_inaccuracy_ladder[ mode ] + data->m_inaccuracy_ladder[ 0 ]
		                    : air ? data->m_inaccuracy_stand[ mode ] + data->m_inaccuracy_jump[ mode ] * air_spread_scale( )
		                    : ( g_ctx.m_local->get_flags( ) & e_flags::fl_ducking ) ? data->m_inaccuracy_crouch[ mode ]
		                                                                           : data->m_inaccuracy_stand[ mode ];
		float inaccuracy = std::max( weapon->get_accuracy_penalty( ), floor );

		const c_vector velocity = g_ctx.m_local->get_velocity( );
		const float max_speed   = data->m_max_speed[ mode ] > 0.f ? data->m_max_speed[ mode ] : 250.f;

		if ( const float move = std::clamp( ( velocity.length_2d( ) - max_speed * 0.34f ) / ( max_speed * 0.61f ), 0.f, 1.f ); move > 0.f )
			inaccuracy += std::pow( move, 0.25f ) * data->m_inaccuracy_move[ mode ];

		if ( air )
			inaccuracy += air_inaccuracy( data, velocity.m_z );

		if ( !std::isfinite( inaccuracy ) )
			return { };

		return { std::clamp( inaccuracy, 0.f, 1.f ), data->m_spread[ mode ] };
	}

	/* fixed draws of FX_FireBullets ( fx_cs_shared.cpp:429-492 ): radius = uniform density * cone, inaccuracy + spread offsets added */
	struct spread_samples_t {
		static constexpr int k_count = 48;

		float m_x0[ k_count ]{ }, m_y0[ k_count ]{ }, m_x1[ k_count ]{ }, m_y1[ k_count ]{ };

		spread_samples_t( )
		{
			for ( int i = 0; i < k_count; i++ ) {
				const float d0 = ( i + 0.5f ) / k_count, t0 = i * 2.39996323f;
				const float d1 = std::fmod( 0.5f + i * 0.61803399f, 1.f ), t1 = 6.28318531f * std::fmod( i * 0.75487767f, 1.f );

				m_x0[ i ] = d0 * std::cos( t0 );
				m_y0[ i ] = d0 * std::sin( t0 );
				m_x1[ i ] = d1 * std::cos( t1 );
				m_y1[ i ] = d1 * std::sin( t1 );
			}
		}
	};

	const spread_samples_t g_spread_samples{ };

	struct capsules_t {
		static constexpr int k_max = 32;

		c_vector m_a[ k_max ]{ }, m_b[ k_max ]{ };
		float m_radius[ k_max ]{ };
		int m_count               = 0;
		const matrix3x4_t* m_from = nullptr;

		void build( const hitbox_resolver_t& resolver, matrix3x4_t* matrix )
		{
			if ( m_from == matrix )
				return;

			m_from  = matrix;
			m_count = 0;

			for ( int i = 0; i < resolver.m_set->m_hit_boxes && m_count < k_max; i++ ) {
				const auto box = resolver.m_set->get_hitbox( i );

				if ( !box || box->m_radius <= 0.f || box->m_bone < 0 || box->m_bone >= 128 )
					continue;

				m_a[ m_count ]      = g_math.vector_transform( box->m_bb_min, matrix[ box->m_bone ] );
				m_b[ m_count ]      = g_math.vector_transform( box->m_bb_max, matrix[ box->m_bone ] );
				m_radius[ m_count ] = box->m_radius;
				m_count++;
			}
		}

		bool hit( const c_vector& eye, const c_vector& dir ) const
		{
			for ( int i = 0; i < m_count; i++ ) {
				if ( ray_segment_distance_sq( eye, dir, k_ray_range, m_a[ i ], m_b[ i ] ) <= m_radius[ i ] * m_radius[ i ] )
					return true;
			}

			return false;
		}
	};

	/* share of the cone aimed at `point` that lands on ANY hitbox of this skeleton */
	float hit_chance( const capsules_t& body, const c_vector& eye, const c_vector& point, const cone_t& cone )
	{
		c_angle angle{ };
		g_math.vector_angles( point - eye, angle );

		c_vector forward{ }, right{ }, up{ };
		g_math.angle_vectors( angle, &forward, &right, &up );

		const auto& s = g_spread_samples;

		int hits = 0;
		for ( int i = 0; i < spread_samples_t::k_count; i++ ) {
			const float x = s.m_x0[ i ] * cone.m_inaccuracy + s.m_x1[ i ] * cone.m_spread;
			const float y = s.m_y0[ i ] * cone.m_inaccuracy + s.m_y1[ i ] * cone.m_spread;

			if ( body.hit( eye, ( forward + right * x + up * y ).normalized( ) ) )
				hits++;
		}

		return static_cast< float >( hits ) / spread_samples_t::k_count;
	}

	/* client.dll LineGoesThroughSmoke( Vector, Vector, bool ), cdecl, vectors by value */
	bool line_through_smoke( const c_vector& from, const c_vector& to )
	{
		using fn_t           = bool( __cdecl* )( c_vector, c_vector, bool );
		static const auto fn = reinterpret_cast< fn_t >( g_modules[ CLIENT_DLL ].find_pattern( "55 8B EC 83 EC 08 8B 15 ? ? ? ? 0F 57 C0" ) );
		return fn && fn( from, to, true );
	}

	/* FX_FireBullets draws per seed 1..256 ( fx_cs_shared.cpp:414 ): x = m_x0 * inaccuracy + m_x1 * spread */
	struct seed_spread_t {
		static constexpr int k_count = 256;

		float m_x0[ k_count ]{ }, m_x1[ k_count ]{ }, m_y0[ k_count ]{ }, m_y1[ k_count ]{ };
		bool m_ok = false;
	};

	const seed_spread_t& seed_spread( )
	{
		static const seed_spread_t table = [ ] {
			seed_spread_t out{ };

			const auto seed   = reinterpret_cast< void( __cdecl* )( int ) >( g_modules[ VSTDLIB_DLL ].find_export( HASH_BT( "RandomSeed" ) ) );
			const auto random = reinterpret_cast< float( __cdecl* )( float, float ) >( g_modules[ VSTDLIB_DLL ].find_export( HASH_BT( "RandomFloat" ) ) );
			if ( !seed || !random )
				return out;

			for ( int i = 0; i < seed_spread_t::k_count; i++ ) {
				seed( i + 1 );
				const float r0 = random( 0.f, 1.f ), t0 = random( 0.f, 6.2831855f );
				const float r1 = random( 0.f, 1.f ), t1 = random( 0.f, 6.2831855f );

				out.m_x0[ i ] = r0 * std::cos( t0 );
				out.m_y0[ i ] = r0 * std::sin( t0 );
				out.m_x1[ i ] = r1 * std::cos( t1 );
				out.m_y1[ i ] = r1 * std::sin( t1 );
			}

			out.m_ok = true;
			return out;
		}( );

		return table;
	}

	/* hitgroup -> menu box { head, chest, stomach, arms, legs }, neck = head ( clarity case 7 ) */
	bool trigger_box_on( const int hit_group, const int config )
	{
		int box = -1;
		switch ( hit_group ) {
		case hitgroup_head:
		case hitgroup_neck: box = 0; break;
		case hitgroup_chest: box = 1; break;
		case hitgroup_stomach: box = 2; break;
		case hitgroup_leftarm:
		case hitgroup_rightarm: box = 3; break;
		case hitgroup_leftleg:
		case hitgroup_rightleg: box = 4; break;
		default: return false;
		}

		return trig_bool( g_variables.m_triggerbot_hitboxes, config * 5 + box );
	}

	bool trigger_hit( const c_vector& eye, const c_vector& end, const int config )
	{
		fire_bullet_data_t bullet{ };
		const float damage = g_auto_wall.get_damage( end, &bullet, true );
		auto* const entity = bullet.m_enter_trace.m_hit_entity;

		if ( damage < 0.f || !entity || !player_list_aim_allowed( entity->get_index( ) ) )
			return false;

		if ( trig_bool( g_variables.m_triggerbot_filter_smoke, config ) && line_through_smoke( eye, end ) )
			return false;

		if ( trig_bool( g_variables.m_triggerbot_filter_enemy_air, config ) && !( entity->get_flags( ) & e_flags::fl_onground ) )
			return false;

		if ( !trig_bool( g_variables.m_triggerbot_through_walls, config ) && bullet.m_penetrate_count < 4 )
			return false;

		if ( trig_bool( g_variables.m_triggerbot_filter_teammates, config ) && !entity->is_enemy( g_ctx.m_local ) )
			return false;

		const int dealt = static_cast< int >( damage );
		if ( dealt < entity->get_health( ) && dealt < trig_int( g_variables.m_triggerbot_min_damage, config ) )
			return false;

		return trigger_box_on( bullet.m_enter_trace.m_hit_group, config );
	}

	/* crosshair-nearest box and the box the lock holds keep it unless another lands this much more ( head taps, no head <-> chest flick ) */
	constexpr float k_hc_keep       = 0.1f;
	constexpr int k_hc_candidates   = 12;
	/* grimv5 target_candidate_grace / target_death_event_grace, s */
	constexpr float k_lock_grace      = 0.15f;
	constexpr float k_lock_death_wait = 0.10f;
	float g_dbg_hc = 1.f, g_dbg_cone = 0.f;

	struct target_t {
		c_base_entity* m_entity               = nullptr;
		n_lagcomp::impl_t::record_t* m_record = nullptr;
		int m_hitbox                          = hitbox_head;
		c_vector m_position{ };
        float m_fov=180.f,m_hc=1.f;
	};

	struct scan_t {
		fov_scorer_t m_scorer{ };
		hitbox_list_t m_hitboxes{ };
		/* boxes past this index = body added by "bodyshot if lethal", only taken when the hit kills */
		int m_lethal_from = 16;
		cone_t m_cone{ };
		float m_fov         = 180.f;
		bool m_live         = true;
		bool m_records      = false;
		int m_only          = 0;
		int m_prefer_entity = 0;
		int m_prefer_hitbox = -1;
        bool m_sticky=false;
	};

    target_t scan_targets(const scan_t& scan) {
        target_t best{};best.m_fov=scan.m_fov;
        const auto eye=g_ctx.m_local->get_eye_position(false);
        const auto expected=g_ctx.m_local->get_origin()+g_ctx.m_local->get_view_offset();
        if(!eye.is_valid()||eye.dist_to_squared(expected)>128.f*128.f)return best;
        const auto punch=g_ctx.m_local->get_punch()*recoil_scale();
        // Lumia enumerates actual client slots, with a fresh native pose for
        // each live target; candidate ranking is exact angular FOV.
        for(int index=1;index<=std::min(64,g_interfaces.m_global_vars_base->m_max_clients);++index){
            if(scan.m_only&&index!=scan.m_only)continue;
            auto* entity=g_interfaces.m_client_entity_list->get<c_base_entity>(index);++g_dbg_players;
            if(!entity||!entity->is_valid_aim_target()||!player_list_aim_allowed(index))continue;
            ++g_dbg_valid;if(entity->has_immunity()){++g_dbg_immune;continue;}
            hitbox_resolver_t resolver{};if(!resolver.setup(entity))continue;
            matrix3x4_t live[128]{};
            const bool live_ready=scan.m_live&&lumia_live_bones(entity,live);
            if(scan.m_live&&!live_ready)++g_dbg_nobones;
            auto* records=scan.m_records?g_lagcomp.m_records[index]:nullptr;
            const int count=records?g_ctx.m_max_allocations:0;
            target_t entity_best{};entity_best.m_fov=scan.m_fov;
            target_t preferred{};preferred.m_fov=scan.m_fov;
            int prefer=-1;
            if(scan.m_sticky&&index==scan.m_prefer_entity&&scan.m_prefer_hitbox>=0)
                for(int slot=0;slot<scan.m_hitboxes.m_count;++slot)if(scan.m_hitboxes.m_boxes[slot]==scan.m_prefer_hitbox)prefer=slot;
            auto consider=[&](int slot,n_lagcomp::impl_t::record_t* record,matrix3x4_t* matrix,const c_vector& origin,target_t& pick,bool any_fov){
                const int hitbox=scan.m_hitboxes.m_boxes[slot];const bool lethal=slot>=scan.m_lethal_from;
                if(hitbox<0||hitbox>=resolver.m_set->m_hit_boxes)return false;
                const auto* box=resolver.m_set->get_hitbox(hitbox);
                if(!box||box->m_bone<0||box->m_bone>=128)return false;
                const auto position=resolver.position(hitbox,matrix);
                if(position.is_zero()||!position.is_valid()||position.dist_to_squared(origin)>160.f*160.f)return false;
                auto angle=g_math.calculate_angle(eye,position);angle-=punch;
                const float fov=n_lumia_aim::calculate_fov(scan.m_scorer.m_view,angle);
                if(!std::isfinite(fov)||fov>scan.m_fov||(!any_fov&&pick.m_entity&&fov>=pick.m_fov))return false;
                bool valid=false;
                const float health=float(entity->get_health());
                if(record){
                    valid=passes_gate(entity,position,eye,true,box->m_group);
                    if(valid&&lethal)valid=g_auto_wall.get_record_damage(position,entity,box->m_group)>=health;
                }else{
                    fire_bullet_data_t bullet{};const float damage=g_auto_wall.get_damage(position,&bullet);
                    const bool wall=bullet.m_penetrate_count<4;
                    const bool aw=GET_VARIABLE(g_variables.m_aimbot_autowall,bool);
                    valid=std::isfinite(damage)&&damage>=float(aw?GET_VARIABLE(g_variables.m_aimbot_min_damage,int):1)&&
                        bullet.m_enter_trace.m_hit_entity==entity&&(!wall||aw)&&(!lethal||damage>=health);
                }
                if(!valid){++g_dbg_gated;return false;}
                pick={entity,record,hitbox,position,fov};
                return true;
            };
            // wide cone: on the picked pose aim at the enabled box most of the cone lands on ( 10-09 hit share )
            auto refine=[&](target_t& pick){
                if(!pick.m_entity||!scan.m_cone.wide())return;
                auto* matrix=pick.m_record?pick.m_record->m_matrix:live;
                const auto origin=pick.m_record?pick.m_record->m_vec_origin:entity->get_origin();
                capsules_t body{};body.build(resolver,matrix);
                const float fov=pick.m_fov;
                pick.m_hc=hit_chance(body,eye,pick.m_position,scan.m_cone);
                float best_score=pick.m_hc+k_hc_keep;
                for(int slot=0;slot<scan.m_hitboxes.m_count;++slot){
                    const int hitbox=scan.m_hitboxes.m_boxes[slot];
                    if(hitbox==pick.m_hitbox||hitbox<0||hitbox>=resolver.m_set->m_hit_boxes)continue;
                    const auto position=resolver.position(hitbox,matrix);
                    if(position.is_zero()||!position.is_valid())continue;
                    const float hc=hit_chance(body,eye,position,scan.m_cone);
                    const float score=hc+(index==scan.m_prefer_entity&&hitbox==scan.m_prefer_hitbox?k_hc_keep:0.f);
                    if(score<=best_score)continue;
                    target_t moved{};
                    if(!consider(slot,pick.m_record,matrix,origin,moved,true))continue;
                    pick=moved;pick.m_hc=hc;best_score=score;
                }
                pick.m_fov=fov;
            };
            for(int pose=live_ready?-1:0;pose<count;++pose){
                auto* record=pose<0?nullptr:&records[pose];
                if(record&&!g_lagcomp.usable(entity,record->m_sim_time))continue;
                auto* matrix=record?record->m_matrix:live;
                const auto origin=record?record->m_vec_origin:entity->get_origin();
                // sticky box = nearest pose over live + every record, not the first ring slot
                if(prefer>=0)consider(prefer,record,matrix,origin,preferred,false);
                if(!preferred.m_entity)for(int slot=0;slot<scan.m_hitboxes.m_count;++slot)consider(slot,record,matrix,origin,entity_best,false);
            }
            if(preferred.m_entity){refine(preferred);return preferred;}
            refine(entity_best);
            if(entity_best.m_entity&&(!best.m_entity||entity_best.m_fov<best.m_fov))best=entity_best;
        }
        return best;
    }

	float ray_depth( const hitbox_resolver_t& resolver, matrix3x4_t* matrix, const c_vector& eye, const c_vector& dir, int& hitbox )
	{
		float best = -1e9f;

		for ( int i = 0; i < resolver.m_set->m_hit_boxes; i++ ) {
			const auto box = resolver.m_set->get_hitbox( i );

			if ( !box || box->m_radius <= 0.f || box->m_bone < 0 || box->m_bone >= 128 )
				continue;

			const auto& bone     = matrix[ box->m_bone ];
			const float distance = std::sqrtf( ray_segment_distance_sq( eye, dir, k_ray_range, g_math.vector_transform( box->m_bb_min, bone ),
			                                                            g_math.vector_transform( box->m_bb_max, bone ) ) );

			if ( box->m_radius - distance > best ) {
				best   = box->m_radius - distance;
				hitbox = i;
			}
		}

		return best;
	}
}

float n_aimbot::impl_t::active_fov( )
{
	if ( !g_ctx.m_local || !g_ctx.m_local->is_alive( ) )
		return 0.f;

	const auto weapon = g_interfaces.m_client_entity_list->get< c_base_entity >( g_ctx.m_local->get_active_weapon_handle( ) );
	if ( !weapon )
		return 0.f;

	return weapon_settings( weapon_class_vars( weapon->get_item_definition_index( ) ) ).m_fov;
}

void n_aimbot::impl_t::on_level_init( )
{
    s_lumia_smoothing={};m_lock_index=0;m_lock_handle=0;m_cam_stamp=0.f;
	m_lock_missing = -1.f;
	m_switch_block = m_recent_until = 0.f;
	m_recent_index = 0;
	m_ns_sent_on   = false;
	m_ns_last_send = 0.f;

	m_ns_window_end = 0.f;
	nospread_apply( false );
}

void n_aimbot::impl_t::release_lock( const float now )
{
	if ( m_lock_index ) {
		m_recent_index = m_lock_index;
		m_recent_until = now + 1.f;
	}

	m_lock_index   = 0;
	m_lock_handle  = 0;
	m_lock_missing = -1.f;
}

void n_aimbot::impl_t::on_player_death( const int victim_index, const bool killed_by_local )
{
	if ( victim_index <= 0 || !g_interfaces.m_global_vars_base )
		return;

	const float now = g_interfaces.m_global_vars_base->m_real_time;
	const float delay = std::clamp( GET_VARIABLE( g_variables.m_aimbot_switch_delay, float ), 0.f, 1.f );

	if ( victim_index == m_lock_index ) {
		release_lock( now );
		m_recent_index = 0;

		if ( killed_by_local )
			m_switch_block = now + delay;
		return;
	}

	/* late event for a lock already freed: a newer lock is never dropped by it */
	if ( victim_index != m_recent_index || now > m_recent_until )
		return;

	m_recent_index = 0;

	if ( killed_by_local && !m_lock_index )
		m_switch_block = now + delay;
}

void n_aimbot::impl_t::nospread_apply( const bool on )
{
	if ( on == m_ns_held )
		return;

	if ( !m_ns_looked_up ) {
		m_ns_looked_up = true;
		m_ns_convar    = g_interfaces.m_convar ? g_interfaces.m_convar->find_var( "weapon_accuracy_nospread" ) : nullptr;
	}

	if ( !m_ns_convar )
		return;

	m_ns_convar->force_value( on ? 1.f : 0.f );
	m_ns_held = on;
}

void n_aimbot::impl_t::run_nospread( )
{
	if ( !g_interfaces.m_engine_client )
		return;

	const bool enabled = GET_VARIABLE( g_variables.m_nospread_enable, bool ) && !g_ctx.m_eject_restoring;

	if ( !g_interfaces.m_engine_client->is_in_game( ) ) {
		m_ns_sent_on    = false;
		m_ns_last_send  = 0.f;
		m_ns_window_end = 0.f;
		nospread_apply( false );
		return;
	}

	const float real_time = g_interfaces.m_global_vars_base ? g_interfaces.m_global_vars_base->m_real_time : 0.f;

	if ( !enabled || real_time >= m_ns_window_end ) {
		m_ns_window_end = 0.f;
		nospread_apply( false );
	}

	if ( !GET_VARIABLE( g_variables.m_nospread_sourcemod, bool ) || g_ctx.m_eject_restoring ) {
		if ( m_ns_sent_on ) {
			g_interfaces.m_engine_client->execute_client_cmd( "sm_nospread 0" );
			m_ns_sent_on = false;
		}
		return;
	}

	const bool want = enabled;

	if ( want == m_ns_sent_on )
		return;

	const float now = g_interfaces.m_global_vars_base ? g_interfaces.m_global_vars_base->m_current_time : 0.f;

	/* 0.05s throttle (curtime 0 always passes). curtime going backwards = map restart, don't throttle. */
	if ( now != 0.f && m_ns_last_send != 0.f && now >= m_ns_last_send && now - m_ns_last_send < 0.05f )
		return;

	g_interfaces.m_engine_client->execute_client_cmd( want ? "sm_nospread 1" : "sm_nospread 0" );

	m_ns_sent_on   = want;
	m_ns_last_send = now;
}

void n_aimbot::impl_t::nospread_pre_move( )
{
	if ( !GET_VARIABLE( g_variables.m_nospread_enable, bool ) )
		return;

	if ( !firing_weapon( ) )
		return;

	nospread_apply( true );
}

void n_aimbot::impl_t::nospread_mark_shot( )
{
	if ( !g_interfaces.m_global_vars_base )
		return;

	const auto weapon = firing_weapon( );
	if ( !weapon )
		return;

	if ( !g_ctx.m_local->can_shoot( weapon ) )
		return;

	{
		const float server_now = g_lagcomp.server_time( );
		const bool record_shot = g_lagcomp.m_shot == n_lagcomp::e_shot::record && g_ctx.m_record;
		const bool live_shot   = g_lagcomp.m_shot == n_lagcomp::e_shot::live;
		const float record_age = record_shot ? ( server_now - g_ctx.m_record->m_sim_time ) * 1000.f : -1.f;
		const bool accepted    = record_shot ? g_lagcomp.is_valid( g_ctx.m_record->m_sim_time, 0.f )
		                                     : ( g_lagcomp.live_accepted( ) || ( live_shot && g_lagcomp.is_hosting( ) ) );

		float latency_in = 0.f, latency_out = 0.f;
		if ( const auto net_channel = g_interfaces.m_engine_client->get_net_channel_info( ) ) {
			latency_in  = net_channel->get_latency( FLOW_INCOMING ) * 1000.f;
			latency_out = net_channel->get_latency( FLOW_OUTGOING ) * 1000.f;
		}

		const float off_pitch = std::remainderf( g_ctx.m_cmd->m_view_point.m_x - g_ctx.old_view_point.m_x, 360.f );
		const float off_yaw   = std::remainderf( g_ctx.m_cmd->m_view_point.m_y - g_ctx.old_view_point.m_y, 360.f );

		botox_dbg_log( "SHOT: gate=%s ent=%d hb=%d rec=%d lv=%d gated=%d age=%.1fms ok=%d centre=%.0fms tick=%d srv=%.3f push=%d ns=%d lat=%.0f/%.0f "
		               "off=%.1f pen=%.3f gnd=%d vz=%.0f wpn=%d spd=%.0f inacc=%.4f hc=%.2f cone=%.4f",
		                   g_dbg_gate ? g_dbg_gate : "-", m_lock_index, m_target_hitbox, ( int )record_shot, ( int )live_shot, g_dbg_gated, record_age,
		                   ( int )accepted, g_lagcomp.window_center( ) * 1000.f, g_ctx.m_cmd->m_tick_count, server_now,
		                   g_lagcomp.push_ticks( ), ( int )GET_VARIABLE( g_variables.m_nospread_enable, bool ), latency_in, latency_out,
		                   std::sqrtf( off_pitch * off_pitch + off_yaw * off_yaw ), weapon->get_accuracy_penalty( ),
		                   ( g_ctx.m_local->get_flags( ) & e_flags::fl_onground ) ? 1 : 0, g_ctx.m_local->get_velocity( ).m_z,
		                   ( int )weapon->get_item_definition_index( ), g_ctx.m_local->get_velocity( ).length_2d( ), weapon_cone( weapon ).m_inaccuracy,
		                   g_dbg_hc, g_dbg_cone );
	}

	if ( !GET_VARIABLE( g_variables.m_nospread_enable, bool ) )
		return;

	float lead = g_interfaces.m_global_vars_base->m_interval_per_tick * 2.f;

	if ( const auto net_channel = g_interfaces.m_engine_client->get_net_channel_info( ) )
		lead += net_channel->get_latency( FLOW_OUTGOING );

	m_ns_window_end = g_interfaces.m_global_vars_base->m_real_time + std::clamp( lead, 0.03f, 0.5f );

	nospread_apply( true );
}

void n_aimbot::impl_t::nospread_frame_stage( const int stage )
{
	if ( stage == e_client_frame_stage::render_start ) {
		nospread_apply( false );
		return;
	}

	if ( stage != e_client_frame_stage::start )
		return;

	const float real_time = g_interfaces.m_global_vars_base ? g_interfaces.m_global_vars_base->m_real_time : 0.f;

	if ( m_ns_window_end != 0.f && real_time < m_ns_window_end )
		nospread_apply( true );
	else
		m_ns_window_end = 0.f;
}

void n_aimbot::impl_t::camlock_frame(const int stage) {
    if(stage!=e_client_frame_stage::render_start||m_cam_stamp==0.f||m_cam_smooth<=1.f)return;
    const auto* globals=g_interfaces.m_global_vars_base;
    if(!globals||globals->m_real_time-m_cam_stamp>.1f||!g_ctx.m_local||!g_ctx.m_local->is_alive()||!can_aimbot()){
        m_cam_stamp=0.f;return;
    }
    if(!std::isfinite(globals->m_frame_time)||globals->m_frame_time<=0.f)return;
    c_angle camera{};g_interfaces.m_engine_client->get_view_angles(camera);
    camera=n_lumia_aim::smooth_angle(camera,{m_cam_pitch,m_cam_yaw,camera.m_z},n_lumia_aim::smoothing_percent(m_cam_smooth),globals->m_frame_time);
    if(std::isfinite(camera.m_x)&&std::isfinite(camera.m_y))g_interfaces.m_engine_client->set_view_angles(camera);
}

bool n_aimbot::impl_t::can_aimbot( )
{
	if ( !GET_VARIABLE( g_variables.m_aimbot_enable, bool ) || g_ctx.m_cmd->m_tick_count == 0 )
		return false;

	auto& key = GET_VARIABLE( g_variables.m_aimbot_key, key_bind_t );
	if ( GET_VARIABLE( g_variables.m_aimbot_on_key, bool ) && key.m_key_style != 0 ) {
        if(key.m_key_style==1&&!(GetAsyncKeyState(key.m_key)&0x8000))return false;
		return g_input.check_input( &key );
    }

	return firing_weapon( ) != nullptr;
}

bool n_aimbot::impl_t::shot_leaves( )
{
	if ( !g_ctx.m_cmd || !g_ctx.m_local || !( g_ctx.m_cmd->m_buttons & ( in_attack | in_second_attack ) ) )
		return false;

	const auto active = g_interfaces.m_client_entity_list->get< c_base_entity >( g_ctx.m_local->get_active_weapon_handle( ) );
	const auto data   = active ? g_interfaces.m_weapon_system->get_weapon_data( active->get_item_definition_index( ) ) : nullptr;
	if ( !data || !data->is_gun( ) )
		return true;

	const auto weapon = firing_weapon( );
	if ( !weapon || !g_ctx.m_local->can_shoot( weapon ) )
		return false;

	/* weapon_csbase.cpp:992, m_iShotsFired clears on release */
	return data->m_full_auto || g_ctx.m_local->get_shots_fired( ) == 0 || weapon->get_burst_shots_remaining( ) > 0 ||
	       weapon->get_item_definition_index( ) == e_item_definition_index::weapon_revolver;
}

/* trigger backtrack: deepest record the centre ray runs through, own time limit, trigger_hit filters on it.
   need >= 0: share of the cone on that record's capsules, else the centre ray alone */
static n_lagcomp::impl_t::record_t* trigger_record( const c_vector& eye, const c_vector& forward, const c_vector& right, const c_vector& up,
                                                    const float range, const int config, const cone_t& cone, const int need )
{
	const float limit = std::clamp( static_cast< float >( trig_int( g_variables.m_triggerbot_backtrack_time, config ) ) / 1000.f, 0.f,
	                                n_lagcomp::impl_t::k_max_backtrack ) +
	                    g_lagcomp.extend( );

	struct pick_t {
		c_base_entity* m_entity               = nullptr;
		n_lagcomp::impl_t::record_t* m_record = nullptr;
		hitbox_resolver_t m_resolver{ };
		float m_depth = 0.f;
		int m_hitbox  = -1;
	} best{ };

	g_entity_cache.enumerate( e_enumeration_type::type_players, [ & ]( c_base_entity* entity ) {
		if ( !entity || !entity->is_valid_aim_target( ) || !player_list_aim_allowed( entity->get_index( ) ) )
			return;

		if ( trig_bool( g_variables.m_triggerbot_filter_teammates, config ) && !entity->is_enemy( g_ctx.m_local ) )
			return;

		if ( trig_bool( g_variables.m_triggerbot_filter_enemy_air, config ) && !( entity->get_flags( ) & e_flags::fl_onground ) )
			return;

		auto* const records = g_lagcomp.m_records[ entity->get_index( ) ];
		hitbox_resolver_t resolver{ };
		if ( !records || !resolver.setup( entity ) )
			return;

		for ( int i = 0; i < g_ctx.m_max_allocations; i++ ) {
			auto* const record = &records[ i ];
			if ( record->m_sim_time <= 0.f || !g_lagcomp.is_valid( record->m_sim_time ) ||
			     entity->get_simulation_time( ) - record->m_sim_time > limit + 1e-3f )
				continue;

			int hitbox        = -1;
			const float depth = ray_depth( resolver, record->m_matrix, eye, forward, hitbox );
			if ( hitbox >= 0 && depth >= 0.f && ( !best.m_entity || depth > best.m_depth ) )
				best = { entity, record, resolver, depth, hitbox };
		}
	} );

	if ( !best.m_entity )
		return nullptr;

	const auto* const box = best.m_resolver.m_set->get_hitbox( best.m_hitbox );
	if ( !box || !trigger_box_on( box->m_group, config ) )
		return nullptr;

	const float along = ( best.m_resolver.position( best.m_hitbox, best.m_record->m_matrix ) - eye ).dot_product( forward );
	if ( along <= 0.f || along > range )
		return nullptr;

	const c_vector point = eye + forward * along;

	if ( trig_bool( g_variables.m_triggerbot_filter_smoke, config ) && line_through_smoke( eye, point ) )
		return nullptr;

	if ( !trig_bool( g_variables.m_triggerbot_through_walls, config ) && !record_visible( best.m_entity, point, eye ) )
		return nullptr;

	const int dealt = static_cast< int >( g_auto_wall.get_record_damage( point, best.m_entity, box->m_group ) );
	if ( dealt < best.m_entity->get_health( ) && dealt < trig_int( g_variables.m_triggerbot_min_damage, config ) )
		return nullptr;

	if ( need >= 0 ) {
		const auto& table = seed_spread( );
		capsules_t body{ };
		body.build( best.m_resolver, best.m_record->m_matrix );

		bool pass = false;
		for ( int i = 0, hits = 0; table.m_ok && i < seed_spread_t::k_count && !pass; i++ ) {
			const float x = table.m_x0[ i ] * cone.m_inaccuracy + table.m_x1[ i ] * cone.m_spread;
			const float y = table.m_y0[ i ] * cone.m_inaccuracy + table.m_y1[ i ] * cone.m_spread;

			if ( body.hit( eye, ( forward + right * x + up * y ).normalized( ) ) )
				pass = ++hits >= need;

			if ( hits + seed_spread_t::k_count - 1 - i < need )
				break;
		}

		if ( !pass )
			return nullptr;
	}

	return best.m_record;
}

/* 0 = no target, 1 = can't fire yet ( target unknown ), 2 = fire. config = trigger slot of the held gun, record = backtrack shot */
static int trigger_state( int& config, n_lagcomp::impl_t::record_t*& record )
{
	if ( !GET_VARIABLE( g_variables.m_triggerbot, bool ) || !g_input.check_input( &GET_VARIABLE( g_variables.m_triggerbot_key, key_bind_t ) ) )
		return 0;

	if ( !g_ctx.m_local || !g_ctx.m_cmd || !g_ctx.m_local->is_alive( ) )
		return 0;

	const auto weapon = g_interfaces.m_client_entity_list->get< c_base_entity >( g_ctx.m_local->get_active_weapon_handle( ) );
	const auto data   = weapon ? g_interfaces.m_weapon_system->get_weapon_data( weapon->get_item_definition_index( ) ) : nullptr;
	if ( !data || !data->is_gun( ) )
		return 0;

	config = trigger_config( weapon->get_item_definition_index( ) );

	/* m_flFlashOverlayAlpha = m_flFlashMaxAlpha - 0x8 ( c_cs_player.h ). NaN ( max 0 ) blocks, as clarity */
	const float& max_alpha = g_ctx.m_local->get_flash_max_alpha( );
	const float flashed    = *reinterpret_cast< const float* >( reinterpret_cast< std::uintptr_t >( &max_alpha ) - 0x8 ) / max_alpha * 100.f;
	if ( trig_bool( g_variables.m_triggerbot_filter_flash, config ) &&
	     !( flashed < static_cast< float >( trig_int( g_variables.m_triggerbot_filter_flash_min, config ) ) ) )
		return 0;

	if ( trig_bool( g_variables.m_triggerbot_filter_self_air, config ) && !( g_ctx.m_local->get_flags( ) & e_flags::fl_onground ) )
		return 0;

	/* r8: fire ready time = FLT_MAX until attack is held ( ItemPostFrame_RevolverResetHaulback ), so hold through the haul-back */
	if ( weapon->get_item_definition_index( ) == e_item_definition_index::weapon_revolver ) {
		const float server_time = g_interfaces.m_global_vars_base->m_interval_per_tick * static_cast< float >( g_ctx.m_local->get_tick_base( ) );
		if ( weapon->get_ammo( ) <= 0 || g_ctx.m_local->get_next_attack( ) > server_time || weapon->get_next_primary_attack( ) > server_time )
			return 1;
	} else if ( !g_ctx.m_local->can_shoot( weapon ) )
		return 1;

	const c_vector eye = g_ctx.m_local->get_eye_position( );

	c_vector forward{ }, right{ }, up{ };
	g_math.angle_vectors( g_ctx.m_cmd->m_view_point, &forward, &right, &up );

	const bool hitchance = trig_bool( g_variables.m_triggerbot_hitchance, config );
	const cone_t cone    = hitchance ? weapon_cone( weapon ) : cone_t{ };
	const int need = hitchance ? static_cast< int >( static_cast< float >( trig_int( g_variables.m_triggerbot_hitchance_amount, config ) ) / 100.f * 256.f ) : -1;

	bool pass = false;
	if ( !hitchance )
		pass = trigger_hit( eye, eye + forward * data->m_range, config );
	else {
		const auto& table = seed_spread( );

		for ( int i = 0, hits = 0; table.m_ok && i < seed_spread_t::k_count && !pass; i++ ) {
			const float x = table.m_x0[ i ] * cone.m_inaccuracy + table.m_x1[ i ] * cone.m_spread;
			const float y = table.m_y0[ i ] * cone.m_inaccuracy + table.m_y1[ i ] * cone.m_spread;

			if ( trigger_hit( eye, eye + ( forward + right * x + up * y ).normalized( ) * data->m_range, config ) )
				pass = ++hits >= need;

			if ( hits + seed_spread_t::k_count - 1 - i < need )
				break;
		}
	}

	if ( !pass && trig_bool( g_variables.m_triggerbot_backtrack, config ) )
		pass = ( record = trigger_record( eye, forward, right, up, data->m_range, config, cone, need ) ) != nullptr;

	return pass ? 2 : 0;
}

void n_aimbot::impl_t::run_triggerbot( )
{
	int config                         = aim_config_general;
	n_lagcomp::impl_t::record_t* record = nullptr;
	const int state                     = trigger_state( config, record );
	if ( state == 0 ) {
		m_trigger_since = -1.f;
		return;
	}

	if ( state == 1 )
		return;

	const float now = g_interfaces.m_global_vars_base->m_real_time;
	if ( m_trigger_since < 0.f )
		m_trigger_since = now;

	if ( ( now - m_trigger_since ) * 1000.f < static_cast< float >( trig_int( g_variables.m_triggerbot_shot_delay, config ) ) )
		return;

	g_ctx.m_cmd->m_buttons |= in_attack;

	/* run_backtrack bails once m_shot is set, so this record keeps the tick */
	if ( record ) {
		g_lagcomp.commit_shot( record );
		botox_dbg_log( "TRIG: bt ent=%d age=%.0fms tick=%d", record->m_player, ( g_lagcomp.server_time( ) - record->m_sim_time ) * 1000.f,
		               g_ctx.m_cmd->m_tick_count );
	}
}

void n_aimbot::impl_t::on_create_move_post( )
{
    m_cam_stamp=0.f;const auto previous=s_lumia_smoothing;s_lumia_smoothing={};
    if(!g_ctx.m_local||!g_ctx.m_cmd||!g_ctx.m_local->is_alive())return;
    const bool camlock=GET_VARIABLE(g_variables.m_aimbot_camlock,bool);
    const bool silent=GET_VARIABLE(g_variables.m_aimbot_silent,bool)&&!camlock;
    const bool trigger=firing_weapon()!=nullptr;
    const auto* globals=g_interfaces.m_global_vars_base;
    const float interval=globals?globals->m_interval_per_tick:1.f/64.f;
    auto* weapon=g_interfaces.m_client_entity_list->get<c_base_entity>(g_ctx.m_local->get_active_weapon_handle());
    const bool can_fire=weapon&&g_ctx.m_local->can_shoot(weapon);
    const bool consecutive=weapon&&previous.weapon==weapon->get_ref_ehandle()&&previous.command+1==g_ctx.m_cmd->m_command_number;
    c_angle camera{};g_interfaces.m_engine_client->get_view_angles(camera);
    aim_settings_t settings{};const bool allowed=can_aimbot();
    // grimv5 target lock: kept while aim is on, freed when invalid; the lock seen dead waits 0.1 s for player_death ( own kill = switch delay )
    const float now=globals?globals->m_real_time:0.f;
    auto* locked=m_lock_index?g_interfaces.m_client_entity_list->get<c_base_entity>(m_lock_index):nullptr;
    if(!allowed||(m_lock_index&&(!locked||locked->get_ref_ehandle()!=m_lock_handle))){locked=nullptr;release_lock(now);}
    if(locked&&!(locked->is_valid_aim_target()&&!locked->has_immunity()&&player_list_aim_allowed(m_lock_index))){
        if(!locked->is_alive())m_switch_block=std::max(m_switch_block,now+k_lock_death_wait);
        locked=nullptr;release_lock(now);
    }
    const bool no_switch=GET_VARIABLE(g_variables.m_aimbot_no_switch,bool);
	const auto find_target = [ & ]( ) -> target_t {
		if ( !allowed ) {
			dbg_gate( "off" );
			return { };
		}

		const auto class_vars = weapon ? weapon_class_vars( weapon->get_item_definition_index( ) ) : nullptr;
		settings              = weapon_settings( class_vars );

		if ( !class_vars || settings.m_fov <= 0.f ) {
			dbg_gate( "fov0" );
			return { };
		}

		if ( weapon->get_ammo( ) <= 0 ) {
			dbg_gate( "noammo" );
			return { };
		}


		const bool backtrack = GET_VARIABLE( g_variables.m_backtrack_enable, bool );
		const bool live_ok   = !backtrack || g_lagcomp.live_accepted( );

		scan_t scan{ };
		scan.m_scorer.setup( silent ? g_ctx.old_view_point : camera, g_ctx.m_local->get_punch()*recoil_scale() );
		scan.m_fov           = settings.m_fov;
		scan.m_cone          = weapon_cone( weapon );

		scan.m_prefer_entity = m_lock_index;
		scan.m_prefer_hitbox = consecutive?previous.hitbox:-1;
        scan.m_sticky=settings.m_smooth>1.f;
		scan.m_live          = live_ok;
		scan.m_records = backtrack && ( GET_VARIABLE( g_variables.m_aimbot_aim_at_backtrack, bool ) || !live_ok );

		if ( class_vars->m_sniper && !g_ctx.m_local->is_scoped( ) ) {
			scan.m_hitboxes.add( hitbox_stomach );
			scan.m_hitboxes.add( hitbox_chest );
			scan.m_hitboxes.add( hitbox_pelvis );
		} else
			scan.m_hitboxes = enabled_hitboxes( class_vars );

		scan.m_lethal_from = scan.m_hitboxes.m_count;
		if ( lethal_body( class_vars ) )
			for ( const int box : { hitbox_chest, hitbox_stomach, hitbox_pelvis } ) {
				bool has = false;
				for ( const int selected : scan.m_hitboxes )
					has |= selected == box;
				if ( !has )
					scan.m_hitboxes.add( box );
			}

		g_dbg_best  = -2.f;
		g_dbg_gated = 0;
		g_dbg_hc    = 1.f;
		g_dbg_cone  = scan.m_cone.m_inaccuracy + scan.m_cone.m_spread;
		g_dbg_players = g_dbg_valid = g_dbg_immune = g_dbg_nobones = g_dbg_void = 0;

		/* m_lock_index set = only the lock is scanned */
		const bool live0 = scan.m_live, records0 = scan.m_records;
		const auto scan_chain = [ & ]( ) {
			scan.m_live    = live0;
			scan.m_records = records0;
			scan.m_only    = m_lock_index;

			target_t found = scan_targets( scan );

			if ( !found.m_entity && backtrack && !records0 ) {
				scan.m_live    = false;
				scan.m_records = true;
				found          = scan_targets( scan );
			}

			if ( !found.m_entity && !live_ok && g_lagcomp.is_hosting( ) ) {
				scan.m_live    = true;
				scan.m_records = false;
				found          = scan_targets( scan );
			}

			scan.m_only = 0;
			return found;
		};

		target_t found{ };
		if ( m_lock_index ) {
			found = scan_chain( );

			if ( found.m_entity )
				m_lock_missing = -1.f;
			else {
				/* lock hidden / out of fov: hold off k_lock_grace, then free it and pick again this tick. no switching = never free */
				if ( m_lock_missing < 0.f )
					m_lock_missing = now;

				if ( no_switch || now - m_lock_missing < k_lock_grace ) {
					g_ctx.m_record = nullptr;
					dbg_gate( "lockwait" );
					return { };
				}

				release_lock( now );
			}
		}

		if ( !found.m_entity ) {
			if ( now < m_switch_block ) {
				g_ctx.m_record = nullptr;
				dbg_gate( "switchdelay" );
				return { };
			}

			found = scan_chain( );
		}

		g_ctx.m_record = found.m_record;
		g_dbg_hc       = found.m_entity ? found.m_hc : 1.f;

		if ( !found.m_entity ) {
			dbg_gate( "notarget" );
			return { };
		}

		dbg_gate( "aim" );
		return found;
	};

    target_t target=find_target();
    // Lumia rechecks ownership after target/bone/visibility work.
    if(target.m_entity&&!can_aimbot())target={};
    const bool aiming=target.m_entity!=nullptr;
    if(aiming){m_lock_index=target.m_entity->get_index();m_lock_handle=target.m_entity->get_ref_ehandle();m_target_hitbox=target.m_hitbox;m_lock_missing=-1.f;}
    m_rcs_aim_burst|=aiming;
    const float strength=m_rcs_stale_punch?0.f:(aiming?settings.m_rcs:rcs_strength(true));
    const auto want=rcs_offset(strength,m_rcs_shots);
    auto publish=[&](c_angle shot){
        shot.normalize();shot.clamp();if(!std::isfinite(shot.m_x)||!std::isfinite(shot.m_y))return false;
        m_shot_pitch=shot.m_x;m_shot_yaw=shot.m_y;m_shot_view_valid=true;m_shot_is_aim=aiming;return true;
    };
    if((g_edgebug.m_found&&GET_VARIABLE(g_variables.m_edgebug_mouse_lock,bool))||g_edge_skip.lock_amount()>0.f){
        publish(g_ctx.old_view_point);return;
    }
    if(!aiming){
        if(silent){m_rcs_applied_x=m_rcs_applied_y=0.f;publish(g_ctx.old_view_point-want);return;}
        // Preserve Botox's standalone RCS/burst-unwind feature. Aimed shots use
        // Lumia's absolute recoil correction below, never this incremental step.
        const auto start=camera;
        const float x=rcs_unwind(m_rcs_applied_x,want.m_x,interval),y=rcs_unwind(m_rcs_applied_y,want.m_y,interval);
        camera.m_x-=x-m_rcs_applied_x;camera.m_y-=y-m_rcs_applied_y;
        m_rcs_applied_x=x;m_rcs_applied_y=y;camera.normalize();camera.clamp();
        if(!std::isfinite(camera.m_x)||!std::isfinite(camera.m_y))return;
        c_angle moved=camera-start;moved.normalize();
        if(std::fabs(moved.m_x)>1e-4f||std::fabs(moved.m_y)>1e-4f)g_interfaces.m_engine_client->set_view_angles(camera);
        publish(g_ctx.old_view_point+moved);return;
    }
    // silent: the bullet leaves at cmd view + punch*scale, only full comp lands on the point ( rcs slider is for the camera )
    auto aim=g_math.calculate_angle(g_ctx.m_local->get_eye_position(false),target.m_position)-( silent ? g_ctx.m_local->get_punch( ) * recoil_scale( ) : want );
    if(!std::isfinite(aim.m_x)||!std::isfinite(aim.m_y))return;
    aim.normalize();aim.clamp();
    const auto input=silent?g_ctx.old_view_point:camera;auto from=input;
    const bool same=consecutive&&previous.target==target.m_entity->get_ref_ehandle()&&previous.hitbox==target.m_hitbox;
    if(silent&&same&&previous.silent){auto delta=input-previous.input;delta.normalize();from=previous.aim+delta;}
    const int smoothing=n_lumia_aim::smoothing_percent(settings.m_smooth);
    auto result=n_lumia_aim::smooth_angle(from,aim,smoothing,interval);
    // Lumia settles on the actual selected native hitbox, then tracks target
    // motion without repeatedly adding the acquisition delay.
    bool settled=smoothing>0&&same&&previous.settled;
    if(smoothing>0&&!settled){
        c_vector direction{};g_math.angle_vectors(result+g_ctx.m_local->get_punch()*recoil_scale(),&direction);
        const auto eye=g_ctx.m_local->get_eye_position(false);
        if(target.m_record){
            // record pose is not where the live model sits: test the ray on its own matrix
            hitbox_resolver_t resolver{};int hitbox=-1;
            settled=resolver.setup(target.m_entity)&&ray_depth(resolver,target.m_record->m_matrix,eye,direction,hitbox)>0.f&&hitbox==target.m_hitbox;
        }else{
            trace_t trace{};
            g_interfaces.m_engine_trace->clip_ray_to_entity(ray_t(eye,eye+direction*8192.f),mask_shot,target.m_entity,&trace);
            settled=trace.m_hit_entity==target.m_entity&&trace.m_hitbox==target.m_hitbox;
        }
    }
    if(settled)result=aim;
    if(silent){
        const float step=GET_VARIABLE(g_variables.m_aimbot_silent_step,float);
        if(step>0.f){auto delta=result-from;delta.normalize();delta.m_x=std::clamp(delta.m_x,-step,step);delta.m_y=std::clamp(delta.m_y,-step,step);result=from+delta;}
        m_rcs_applied_x=m_rcs_applied_y=0.f;
    }else{
        m_rcs_applied_x=want.m_x;m_rcs_applied_y=want.m_y;
        if(camlock){m_cam_pitch=aim.m_x;m_cam_yaw=aim.m_y;m_cam_smooth=settings.m_smooth;m_cam_stamp=std::max(globals->m_real_time,1e-3f);}
        g_interfaces.m_engine_client->set_view_angles(result);
    }
    if(!publish(result))return;
    s_lumia_smoothing={target.m_entity->get_ref_ehandle(),weapon->get_ref_ehandle(),g_ctx.m_cmd->m_command_number,target.m_hitbox,input,result,silent,settled};
    // shot still short of the point (smooth / step): run_backtrack picks the tick off the real ray
    auto miss=result-aim;miss.normalize();
    const bool on_aim=std::fabs(miss.m_x)<1e-3f&&std::fabs(miss.m_y)<1e-3f;
    if(silent&&can_fire&&trigger&&on_aim)g_lagcomp.commit_shot(target.m_record);
}

void n_aimbot::impl_t::run_backtrack( )
{
	if ( !GET_VARIABLE( g_variables.m_backtrack_enable, bool ) || g_lagcomp.m_shot != n_lagcomp::e_shot::none )
		return;

	const auto weapon = firing_weapon( );
	if ( !weapon || !g_ctx.m_local->can_shoot( weapon ) )
		return;

	c_angle bullet = m_shot_view_valid ? c_angle( m_shot_pitch, m_shot_yaw, 0.f ) : g_ctx.m_cmd->m_view_point;
	bullet += g_ctx.m_local->get_punch( ) * recoil_scale( );
	bullet.normalize( );

	c_vector dir{ };
	g_math.angle_vectors( bullet, &dir );

	const auto eye     = g_ctx.m_local->get_eye_position( false );
	const bool live_ok = g_lagcomp.live_accepted( );
	const cone_t cone  = weapon_cone( weapon );

	/* clarity FUN_3c531170: every fire cmd goes out on the tick of the candidate nearest the bullet. a miss left on the
	   cmd tick is scored on the live body = behind the wall it just ran to, spread can still land on the near record.
	   only candidates the cone can reach ( + 4u server bone slack ); wide cone: of the 8 nearest, most of the cone that lands */
	struct pick_t {
		c_base_entity* m_entity               = nullptr;
		n_lagcomp::impl_t::record_t* m_record = nullptr;
		matrix3x4_t* m_matrix                 = nullptr;
		hitbox_resolver_t m_resolver{ };
		float m_score = -1e9f, m_depth = 0.f, m_hc = -1.f;
		int m_hitbox = -1;
	};

	constexpr int k_top = 8;
	pick_t top[ k_top ]{ };
	int n_top = 0, records = 0, usable = 0, unreachable = 0;

	g_entity_cache.enumerate( e_enumeration_type::type_players, [ & ]( c_base_entity* entity ) {
		if ( !entity || !entity->is_valid_aim_target( ) || entity->has_immunity( ) || !player_list_aim_allowed( entity->get_index( ) ) )
			return;

		hitbox_resolver_t resolver{ };
		if ( !resolver.setup( entity ) )
			return;

		const auto consider = [ & ]( n_lagcomp::impl_t::record_t* record, matrix3x4_t* matrix, const c_vector& origin ) {
			int hitbox        = -1;
			const float depth = ray_depth( resolver, matrix, eye, dir, hitbox );
			const float dist  = std::max( ( origin + c_vector( 0.f, 0.f, k_body_center ) - eye ).length( ), 1.f );

			if ( hitbox < 0 )
				return;

			if ( depth < -( k_bt_near_miss + dist * ( cone.m_inaccuracy + cone.m_spread ) ) ) {
				unreachable++;
				return;
			}

			/* top list, deepest ( per distance ) first */
			const float score = depth / dist;
			int at            = n_top < k_top ? n_top++ : k_top - 1;
			if ( at == k_top - 1 && n_top == k_top && top[ at ].m_entity && score <= top[ at ].m_score )
				return;

			for ( ; at > 0 && top[ at - 1 ].m_score < score; at-- )
				top[ at ] = top[ at - 1 ];

			top[ at ] = { entity, record, matrix, resolver, score, depth, -1.f, hitbox };
		};

		if ( live_ok )
			if ( auto* bones = live_bones( entity ) )
				consider( nullptr, bones, entity->get_abs_origin( ) );

		const auto record_list = g_lagcomp.m_records[ entity->get_index( ) ];
		if ( !record_list )
			return;

		for ( int i = 0; i < g_ctx.m_max_allocations; i++ ) {
			auto* record = &record_list[ i ];

			if ( record->m_sim_time <= 0.f )
				continue;

			records++;

			if ( !g_lagcomp.usable( entity, record->m_sim_time ) )
				continue;

			usable++;
			consider( record, record->m_matrix, record->m_vec_origin );
		}
	} );

	if ( cone.wide( ) )
		for ( int i = 0; i < n_top; i++ ) {
			capsules_t body{ };
			body.build( top[ i ].m_resolver, top[ i ].m_matrix );
			top[ i ].m_hc = hit_chance( body, eye, eye + dir * 100.f, cone );
		}

	/* sorted by depth: strict > keeps the deeper one on a hit share tie */
	pick_t best{ };
	for ( int i = 0; i < n_top; i++ )
		if ( !best.m_entity || top[ i ].m_hc > best.m_hc )
			best = top[ i ];

	if ( !best.m_entity ) {
		if ( records > 0 )
			botox_dbg_log( "BT: none live=%d recs=%d ok=%d far=%d centre=%.0fms", ( int )live_ok, records, usable, unreachable, g_lagcomp.window_center( ) * 1000.f );
		return;
	}

	m_target_hitbox = best.m_hitbox;
	g_lagcomp.commit_shot( best.m_record );

	botox_dbg_log( "BT: pick=%s ent=%d hb=%d age=%.0fms depth=%.1f hc=%.2f cone=%.4f vis=%d recs=%d ok=%d far=%d tick=%d", best.m_record ? "rec" : "live",
	               best.m_entity->get_index( ), best.m_hitbox,
	               best.m_record ? ( g_lagcomp.server_time( ) - best.m_record->m_sim_time ) * 1000.f : -1.f, best.m_depth, best.m_hc,
	               cone.m_inaccuracy + cone.m_spread,
	               ( int )record_visible( best.m_entity, best.m_resolver.position( best.m_hitbox, best.m_matrix ), eye ), records, usable, unreachable,
	               g_ctx.m_cmd->m_tick_count );
}

void n_aimbot::impl_t::run_zeusbug( )
{
	const auto cmd = g_ctx.m_cmd;

	if ( m_zb_select ) {
		const int select = m_zb_select;
		const bool back  = m_zb_back;
		const bool next  = cmd->m_command_number == m_zb_cmd + 1;
		m_zb_select      = 0;

		if ( next ) {
			cmd->m_weapon_select = select;
			botox_dbg_log( "ZB: cmd=%d select=%d %s", cmd->m_command_number, select, back ? "back" : "zeus" );

			if ( !back && GET_VARIABLE( g_variables.m_zeusbug_swapback, bool ) ) {
				if ( const auto held = g_interfaces.m_client_entity_list->get< c_base_entity >( g_ctx.m_local->get_active_weapon_handle( ) ) ) {
					m_zb_select = held->get_index( );
					m_zb_cmd    = cmd->m_command_number;
					m_zb_back   = true;
				}
			}
			return;
		}
	}

	if ( !GET_VARIABLE( g_variables.m_zeusbug, bool ) || !g_input.check_input( &GET_VARIABLE( g_variables.m_zeusbug_key, key_bind_t ) ) )
		return;

	const auto weapon = firing_weapon( );
	if ( !weapon || !g_ctx.m_local->can_shoot( weapon ) || Web_BlockFire( ) )
		return;

	const auto weapons = g_ctx.m_local->get_weapons_handle( );
	for ( int i = 0; i < 64; ++i ) {
		const auto handle = weapons[ i ];
		if ( !handle || handle == 0xFFFFFFFF )
			continue;

		const auto entity = reinterpret_cast< c_base_entity* >( g_interfaces.m_client_entity_list->get_client_entity_from_handle( handle ) );
		if ( !entity || entity->get_item_definition_index( ) != e_item_definition_index::weapon_taser )
			continue;

		m_zb_select = entity->get_index( );
		m_zb_cmd    = cmd->m_command_number;
		m_zb_back   = false;
		return;
	}
}

namespace
{
	struct stab_t {
		c_base_entity* m_entity               = nullptr;
		n_lagcomp::impl_t::record_t* m_record = nullptr;
		float m_distance                      = 0.f;
		float m_yaw                           = 0.f;
		c_angle m_aim{ };
	};

	/* CKnife only: the taser / fists have no backstab ( SwingOrStab ) */
	bool is_knife( c_base_entity* weapon )
	{
		const auto client_class = weapon ? weapon->get_client_class( ) : nullptr;
		return client_class && ( client_class->m_class_id == e_class_ids::c_knife || client_class->m_class_id == e_class_ids::c_knife_gg );
	}

	/* the stab ray meets their box before the world / another player: line first, then the server's hull fallback ( weapon_knife.cpp:333-343 ) */
	bool stab_reaches( c_base_entity* target, c_vector box_mins, c_vector box_maxs, const c_vector& eye, const c_vector& forward )
	{
		constexpr unsigned int k_mask = mask_solid | contents_debris | contents_hitbox;
		const c_vector end = eye + forward * n_backstab::k_range;
		c_trace_filter filter( [ target ]( c_base_entity* hit, int ) { return hit != g_ctx.m_local && hit != target; } );

		float line_at       = 1.f;
		const bool line_hit = n_backstab::segment_hits_box( eye, end, box_mins, box_maxs, line_at );

		ray_t line_ray( eye, end );
		c_game_trace line_block{ };
		g_interfaces.m_engine_trace->trace_ray( line_ray, k_mask, &filter, &line_block );
		if ( line_hit && line_at <= line_block.m_fraction + 0.0001f )
			return true;

		if ( line_block.m_fraction < 1.f )
			return false;

		const c_vector hull( n_backstab::k_hull_xy, n_backstab::k_hull_xy, n_backstab::k_hull_z );
		box_mins -= hull;
		box_maxs += hull;

		float hull_at = 1.f;
		if ( !n_backstab::segment_hits_box( eye, end, box_mins, box_maxs, hull_at ) )
			return false;

		ray_t hull_ray( eye, end, hull * -1.f, hull );
		c_game_trace hull_block{ };
		g_interfaces.m_engine_trace->trace_ray( hull_ray, k_mask, &filter, &hull_block );
		return hull_at <= hull_block.m_fraction + 0.0001f;
	}

	/* box = their live one or a record's. aim = box centre at your eye height */
	bool stab_candidate( c_base_entity* target, n_lagcomp::impl_t::record_t* record, const c_vector& origin, const c_vector& mins, const c_vector& maxs,
	                     const float yaw, const c_vector& eye, stab_t& out )
	{
		c_vector box_mins{ }, box_maxs{ }, aim_point{ }, closest{ };
		if ( !n_backstab::aim_data( origin, mins, maxs, eye, box_mins, box_maxs, aim_point, closest ) )
			return false;

		c_angle aim = g_math.calculate_angle( eye, aim_point );
		aim.clamp( );
		if ( !std::isfinite( aim.m_x ) || !std::isfinite( aim.m_y ) )
			return false;

		c_vector forward{ };
		g_math.angle_vectors( aim, &forward );
		if ( !n_backstab::can_backstab( forward, yaw, g_ctx.m_local->get_origin( ), origin ) || !stab_reaches( target, box_mins, box_maxs, eye, forward ) )
			return false;

		out = { target, record, eye.dist_to( closest ), yaw, aim };
		return true;
	}
}

void n_aimbot::impl_t::run_backstab( )
{
	/* raw replay frame ( state 0, -1 = no playback ): the recorder lays its own cmd right after, a stab would half survive ( view + tick, no attack ) */
	const auto cmd  = g_ctx.m_cmd;
	const bool ours = g_movement_recorder.play_state( ) != 0;
	if ( !GET_VARIABLE( g_variables.m_backstab, bool ) || !g_input.check_input( &GET_VARIABLE( g_variables.m_backstab_key, key_bind_t ) ) || !cmd ||
	     cmd->m_tick_count == 0 || !g_ctx.m_local || Web_BlockFire( ) || !ours )
		return;

	if ( !is_knife( g_interfaces.m_client_entity_list->get< c_base_entity >( g_ctx.m_local->get_active_weapon_handle( ) ) ) )
		return;

	/* grimv5: sim the final cmd again, the server swings from where it ends */
	c_user_cmd probe = *cmd;
	g_prediction.restore_entity_to_predicted_frame( g_interfaces.m_prediction->m_commands_predicted - 1 );
	g_prediction.m_bounds_max_speed = g_prediction.m_real_max_speed;
	g_prediction.begin( g_ctx.m_local, &probe );

	/* nearest live box first, records only when no live one is in reach */
	const c_vector eye = g_ctx.m_local->get_eye_position( false );
	stab_t best{ };
	const auto scan = [ & ]( const bool records ) {
		g_entity_cache.enumerate( e_enumeration_type::type_players, [ & ]( c_base_entity* entity ) {
			float yaw = 0.f;
			if ( !entity || !entity->is_valid_aim_target( ) || entity->has_immunity( ) || ( entity->get_flags( ) & e_flags::fl_frozen ) ||
			     !player_list_aim_allowed( entity->get_index( ) ) || !g_lagcomp.foot_yaw( entity, yaw ) )
				return;

			stab_t found{ };
			if ( !records ) {
				const auto collide = entity->get_collideable( );
				if ( collide && stab_candidate( entity, nullptr, entity->get_origin( ), collide->get_obb_mins( ), collide->get_obb_maxs( ), yaw, eye, found ) &&
				     ( !best.m_entity || found.m_distance < best.m_distance ) )
					best = found;
				return;
			}

			auto* const list = g_lagcomp.m_records[ entity->get_index( ) ];
			for ( int i = 0; list && i < g_ctx.m_max_allocations; i++ ) {
				auto* const record = &list[ i ];
				if ( record->m_handle != entity->get_ref_ehandle( ) || record->m_maxs.m_z <= record->m_mins.m_z || !g_lagcomp.is_valid( record->m_sim_time ) )
					continue;

				if ( stab_candidate( entity, record, record->m_vec_origin, record->m_mins, record->m_maxs, record->m_foot_yaw, eye, found ) &&
				     ( !best.m_entity || found.m_distance < best.m_distance ) )
					best = found;
			}
		} );
	};

	scan( false );
	if ( !best.m_entity )
		scan( true );

	g_prediction.end( g_ctx.m_local );
	g_prediction.m_bounds_max_speed = 0.f;

	static int s_logged = 0;
	const int state     = best.m_entity ? best.m_entity->get_index( ) * 2 + ( best.m_record ? 1 : 0 ) : 0;
	if ( state != s_logged ) {
		s_logged = state;
		if ( best.m_entity )
			botox_dbg_log( "BS: stab ent=%d %s age=%.0fms dist=%.1f aim=%.1f/%.1f foot=%.1f tick=%d", best.m_entity->get_index( ), best.m_record ? "rec" : "live",
			               best.m_record ? ( g_lagcomp.server_time( ) - best.m_record->m_sim_time ) * 1000.f : -1.f, best.m_distance, best.m_aim.m_x,
			               best.m_aim.m_y, best.m_yaw, cmd->m_tick_count );
		else
			botox_dbg_log( "BS: none" );
	}

	if ( !best.m_entity )
		return;

	/* create_move's shot guard turns the cmd to it + fixes the move ( same road as a silent aim shot ) */
	m_shot_pitch      = best.m_aim.m_x;
	m_shot_yaw        = best.m_aim.m_y;
	m_shot_view_valid = m_shot_is_aim = m_bs_hit = true;

	cmd->m_buttons = ( cmd->m_buttons & ~in_attack ) | in_second_attack;

	g_lagcomp.commit_shot( best.m_record );
	g_misc.force_lagpush( );
}

void n_aimbot::impl_t::rcs_track( )
{
	if ( !g_ctx.m_local || !g_ctx.m_local->is_alive( ) ) {
		m_rcs_shots = m_rcs_last_game_shots = 0;
		m_rcs_applied_x = m_rcs_applied_y = 0.f;
		m_rcs_stale_punch = false;
		m_rcs_aim_burst   = false;
		return;
	}

	const auto weapon     = g_interfaces.m_client_entity_list->get< c_base_entity >( g_ctx.m_local->get_active_weapon_handle( ) );
	const short weapon_id = weapon ? weapon->get_item_definition_index( ) : 0;

	const c_angle punch = g_ctx.m_local->get_punch( );
	const bool punch_up = std::fabsf( punch.m_x ) + std::fabsf( punch.m_y ) >= 0.02f;

	if ( weapon_id != m_rcs_last_weapon ) {
		botox_dbg_log( "RCS: weapon %d -> %d punch=%.2f/%.2f stale=%d", m_rcs_last_weapon, weapon_id, punch.m_x, punch.m_y,
		                   ( int )punch_up );

		m_rcs_last_weapon = weapon_id;
		m_rcs_shots       = 0;
		m_rcs_stale_punch = punch_up;
	}

	if ( !punch_up ) {
		m_rcs_shots       = 0;
		m_rcs_stale_punch = false;
		m_rcs_aim_burst   = false;
	}

	const int game_shots = g_ctx.m_local->get_shots_fired( );

	if ( game_shots > m_rcs_last_game_shots )
		m_rcs_shots += game_shots - m_rcs_last_game_shots;

	m_rcs_last_game_shots = game_shots;
}

float n_aimbot::impl_t::rcs_strength( const bool gated )
{
	if ( !g_ctx.m_local || !g_ctx.m_cmd || !g_ctx.m_local->is_alive( ) )
		return 0.f;

	if ( gated && GET_VARIABLE( g_variables.m_aimbot_rcs_only_with_aimbot, bool ) && !m_rcs_aim_burst )
		return 0.f;

	const auto weapon = g_interfaces.m_client_entity_list->get< c_base_entity >( g_ctx.m_local->get_active_weapon_handle( ) );
	if ( !weapon )
		return 0.f;

	return weapon_settings( weapon_class_vars( weapon->get_item_definition_index( ) ) ).m_rcs;
}