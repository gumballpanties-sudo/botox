#pragma once
#include "../../globals/includes/includes.h"
#include "screen_image_pure.h"
#include <atomic>
#include <iterator>
#include <string>
#include <vector>

struct IDirect3DTexture9;
struct IDirect3DDevice9;

namespace n_misc
{
	struct spectator_data_t {
		std::string m_text          = { };
		IDirect3DTexture9* m_avatar = { };
		c_color m_color             = { };
		int m_index                 = { };
	};

	/* one row, shared by every style's collect pass. avatar = INDEX, never a texture:
	   on_remove_entity frees it the frame a player leaves. */
	struct spectator_entry_t {
		std::string m_name        = { };
		std::string m_target_name = { };
		std::string m_mode    = { };
		int m_obs_mode        = { };
		int m_index           = { };
		int m_team            = { };
		bool m_fake_player    = { };
		bool m_watching_local = { };
		int m_target_index        = { };
		int m_target_team         = { };
		bool m_target_fake_player = { };
	};

	std::string watermark_label( );
	std::string watermark_brand( );

	/* m_spectators_list_always_show before the menu-open force ( misc.cpp always_show_scope_t ): requiem tells its two
	   visibility styles apart by the real setting */
	inline bool spectators_always_show_cfg = false;

	struct clantag_frame_t {
		std::string m_text = { };
		float m_hold       = 1.f;
	};
	std::vector< clantag_frame_t > parse_clantag_frames( const std::string& value, float fallback_hold );
	std::string join_clantag_frames( const std::vector< clantag_frame_t >& frames );
	/* engine shows broken utf-8 as '?': keeps valid code points only ( no U+FFFD ), cesu-8 pairs joined, controls -> space */
	std::string clantag_clean( const std::string& text );
	/* server keeps 15 bytes ( MAX_CLAN_TAG_LENGTH 16 ) */
	constexpr size_t k_clantag_bytes = 15;

	/* trimmed, empties dropped */
	std::vector< std::string > split_cvars( const std::string& value, char separator );
	void exec_cvars( );

	inline ImVec4 g_watermark_box{ };
	inline ImVec4 g_watermark_gif_box{ };

	/* visuals > images ( spectator_list.cpp ), render thread only. text = m_screen_images_list: re-parsed
	   when a config load changed it; commit writes menu edits / drags back ( a load that landed meanwhile wins ) */
	std::vector< n_screen_image::image_t >& screen_images( const std::string& text );
	void screen_images_commit( std::string& text );
	/* false = nothing decoded yet ( empty path, url downloading, bad file ) */
	bool screen_image_info( const std::string& path, int& width, int& height, int& frames );
	void screen_image_reload( const std::string& path );
	/* lua render.image ( lua_api.cpp ), render thread. key = "path|stamp": decoded on first use, freed by lua_image_sweep
	   ( on_end_scene ) 10 s after its last draw */
	IDirect3DTexture9* lua_image_frame( const std::string& key );
	void lua_image_sweep( );

	struct media_look_t {
		bool m_box     = true;
		ImU32 m_title  = IM_COL32( 255, 255, 255, 255 );
		ImU32 m_artist = IM_COL32( 146, 144, 145, 255 );
		int m_fx       = 0;
	};

	struct world_texture_preset_t {
		const char* m_label;
		const char* m_texture;
	};

	inline constexpr world_texture_preset_t world_texture_presets[] = {
		{ "off", nullptr },
		{ "dev", "dev/dev_measuregeneric01b" },
		{ "dev orange", "dev/dev_measuregeneric01" },
		{ "dev wall", "dev/dev_measurewall01a" },
		{ "grid", "dev/graygrid" },
		{ "snow", "ground/snow01" },
		{ "snow field", "dev/snowfield" },
		{ "ice", "ground/ice01" },
		{ "cobblestone", "cobblestone/hr_c/inferno/cobblestone_a" },
		{ "sandstone", "anubis/sandstone01" },
		{ "grass", "grass/hr_grass/grass_a" },
		{ "grass old", "nature/ground_grass01" },
		{ "dirt", "nature/dirtfloor006a" },
		{ "mud", "hr_massive/mud_ground_1" },
		{ "sand", "nature/sandfloor010a" },
		{ "gravel", "ground/hr_g/hr_gravel_001_color" },
		{ "rock", "nature/rockwall007" },
		{ "stone", "stone/hr_stone/hr_stone_a" },
		{ "concrete floor", "concrete/concretefloor008a" },
		{ "concrete wall", "concrete/concretewall004a" },
		{ "brick", "brick/brickwall008a" },
		{ "plaster", "plaster/plasterwall003a" },
		{ "mudbrick", "de_dust/hr_dust/hr_dust_mudbrick_01_color" },
		{ "tile", "tile/hr_t/inferno/tile_a" },
		{ "herringbone", "tile/hr_t/inferno/herringbone_a" },
		{ "roof tile", "tile/hr_t/inferno/roofing_tile_a" },
		{ "marble", "de_mirage/marble/de_mirage_marble_01" },
		{ "asphalt", "asphalt/hr_c/hr_asphalt_001" },
		{ "wood floor", "wood/woodfloor005a" },
		{ "wood wall", "wood/woodwall009a" },
		{ "metal floor", "metal/metalfloor001a" },
		{ "metal wall", "metal/metalwall001a" },
		{ "metal roof", "metal/metalroof005a" },
		{ "carpet", "carpet/carpet03" },
		{ "white", "vgui/white" },
		{ "custom", nullptr },
	};
	inline constexpr int world_texture_preset_count  = static_cast< int >( std::size( world_texture_presets ) );
	inline constexpr int world_texture_preset_custom = world_texture_preset_count - 1;

	// index = m_world_texture_preset / m_world_texture_custom slot (7)
	inline constexpr const char* world_texture_categories[] = { "ground", "floors", "walls", "wood", "metal", "roofs / ceilings", "other" };
	inline constexpr int world_texture_category_count = static_cast< int >( std::size( world_texture_categories ) );

	bool media_player_donor_look( int style, media_look_t& look );
	void media_player_donor_frame( ImDrawList* list, ImVec2 min, ImVec2 max, int style );

	struct impl_t {
		struct practice_t {
			c_angle saved_angles    = { };
			c_vector saved_position = { };		} practice;

		void on_create_move_pre( );

		void on_end_scene( );

		void on_paint_traverse( );

		void on_frame_stage_notify( int stage );

		void on_level_shutdown( );

		// game thread, g_ctx.m_eject_restoring up: convars + materials these toggles hold go back
		void on_eject( );

		void performance( bool restore = false );

		void force_lagpush( );

		/* every cmd, dead too (resets its tries) */
		void auto_buy( );
		int m_auto_buy_tries = 0;
		void auto_revive( );

	private:
		void draw_watermark( );
		void draw_watermark_kamibebra( );
		void draw_watermark_clarity( );
		void draw_watermark_clarity_v2( );
		void draw_watermark_delusional( );
		void draw_watermark_interwebz( );
		void draw_watermark_havoc( );
		void draw_watermark_onetap( );
		void draw_watermark_airflow( );
		void draw_watermark_evolve( );
		void draw_watermark_legendware( );
		void draw_watermark_interium( );
		void draw_watermark_skebob( );
		void draw_watermark_cumidere( );
		void draw_watermark_illusory( );
		void draw_watermark_lumi( );
		void draw_watermark_billware( );
		void draw_watermark_dna( );
		void draw_watermark_dna_clarity( );
		void draw_watermark_cucumber( );
		void draw_watermark_howeweware( );
		void draw_watermark_gamesense( );
		void draw_watermark_millionware_v1( );
		void draw_watermark_lobotomy_v2( );
		void draw_watermark_grimoire( );
		void draw_watermark_datashell( );
		void draw_watermark_requiem( );
		void draw_watermark_primordial( );
		void draw_watermark_gif( );
		void draw_screen_images( );
		void draw_media_player( );
		void update_clantag( );
		void practice_window_think( );
		void disable_post_processing( );
		void remove_panorama_blur( );
		void remove_smoke( );
		void remove_flash( );
		void flash_debug( );
		void old_shaders( );
		void world_modulation( );
		void world_texture( );
		void force_maxunlag( );
		void force_host_lagcomp( );
		void fix_offline_ping( );
		void force_crosshair( );

		void draw_spectator_list( );
		void draw_spectating_local( );

		/* keep_dead_target: also watchers of a dead player ( server keeps it 0.5 s / 3 s; requiem + primordial never check alive ) */
		void collect_spectators( std::vector< spectator_entry_t >& out, bool all_players = false, bool keep_hltv = false, bool keep_dead_target = false );

		void draw_spectator_list_delusional( );
		void draw_spectator_list_interwebz( );
		void draw_spectator_list_winxp( );
		void draw_spectator_list_clarity( );

		void draw_spectator_list_chillware( );

		void draw_spectator_list_lobotomy( );
		void draw_spectator_list_kamibebra( );

		void draw_spectator_list_clarity_v2( );

		void draw_spectator_list_eyes( );

		void draw_spectator_list_cumhacck( );

		void draw_spectator_list_airplane( );
		void draw_spectator_list_bhopcheat( );
		void draw_spectator_list_millionware( );
		void draw_spectator_list_aimware( );
		void draw_spectator_list_havoc( );
		void draw_spectator_list_onetap( );
		void draw_spectator_list_airflow( );
		void draw_spectator_list_evolve( );
		void draw_spectator_list_legendware( );
		void draw_spectator_list_interium( );

		void draw_spectator_list_chillware_v2( );

		void draw_spectator_list_skebob( );
		void draw_spectator_list_cumidere( );
		void draw_spectator_list_illusory( );
		void draw_spectator_list_lumi( );
		void draw_spectator_list_lumi_new( );
		void draw_spectator_list_lumi_interwebz( );
		void draw_spectator_list_kamidere( );
		void draw_spectator_list_billware( );
		void draw_spectator_list_inkabanium( );
		void draw_spectator_list_dna( );
		void draw_spectator_list_cucumber( );
		void draw_spectator_list_howeweware( );
		void draw_spectator_list_gamesense( );
		void draw_spectator_list_millionware_v1( );
		void draw_spectator_list_hotwheels_v1( );
		void draw_spectator_list_grimoire( );
		void draw_spectator_list_datashell( );
		void draw_spectator_list_requiem( );
		void draw_spectator_list_primordial( );

	public:
		/* gifs + gdi+ + eyes art, render thread only. textures_only = Reset hook (decoded gifs stay), full = unload */
		void release_spectator_textures( bool textures_only = false );
	};
}

inline n_misc::impl_t g_misc{ };

void on_hit_marker( );
void on_hit_sound( );
void on_healthshot( int trigger );
void on_death_particles( int victim_index, int attacker_index );
/* main thread only. name missing from ParticleEffectNames = client side precache first, false = table refused it */
bool dispatch_particle( const char* name, const c_vector& origin, const c_angle& angles );
/* clarity v2 footstep fx, order = menu combo */
inline constexpr const char* k_footstep_particles[] = { "blood_impact_mist_heavy", "chicken_gone_feathers", "molotov_explosion_child_fireball1",
	                                                    "slime_splash_01_reversed", "confetti_C_omni", "water_splash_01", "water_splash_02_surface2" };
bool dispatch_sparks( const c_vector& origin, int magnitude, int trail_length );
void kill_effects_paint( );
void kill_effects_world( const c_vector& origin, const c_angle& angles );
void kill_effects_capture( IDirect3DDevice9* device );
void kill_effects_release_textures( );
void kill_effects_shutdown( );
bool kill_effects_hides_ragdoll( int entity_index );
bool kill_effects_shows_ragdoll( int entity_index );
bool kill_effects_wants_ragdoll_dme( );
/* main thread, kill_effects_paint only: disc billboard in the z tested kill fx world pass, offsets in radius units */
void kill_effects_disc( const c_vector& at, float radius, float x0, float y0, float x1, float y1, unsigned int color );
/* same pass: soul shape ( n_particle_shape combo, spin 0..1 ), glow nullptr = none. shape 0 + glow = glow only, like soul */
void kill_effects_shape( const c_vector& at, float size, int shape, const c_color& color, const c_color* glow, float alpha, float spin );
/* same pass, glyph on the world plane u / v ( unit, orthogonal ) instead of facing the view, no glow */
void kill_effects_shape_plane( const c_vector& at, const c_vector& u, const c_vector& v, float size, int shape, const c_color& color, float alpha );
inline constexpr int k_precip_clipart = 4; // m_precipitation_type combo index, no engine rain entity
/* kill_effects_paint only: dt = kfx step, eye / fwd = last view origin / forward ( fwd zero = no facing cull ) */
void precip_clipart_paint( float dt, const c_vector& eye, const c_vector& fwd );
void typing_bubbles_on_key( unsigned int msg, long long_param );
bool typing_bubbles_local( );
void typing_bubbles_paint( );
void ragdoll_force_hook( );
void ragdoll_force_unhook( );
void RenderHitmarker( );

/* inject splash: begin = attach, step = boot stage done (init thread), draw = end_scene.
   active = splash still up, screen passes hold off till it is gone.
   eject (main thread, blocking <=1.5s each): begin = splash fades in and covers, end = work done, fades out */
void boot_screen_begin( );
void boot_screen_step( );
void boot_screen_draw( );
bool boot_screen_active( );
void boot_screen_eject_begin( );
void boot_screen_eject_end( );
/* render thread, after ImGui::Render: every other overlay vertex scaled by the reveal (0 under the splash) */
void boot_screen_fade_others( ImDrawData* draw_data );
/* airflow blur over the whole back buffer, tinted, passes = strength. false = no blur this frame */
bool screen_blur_fullscreen( ImDrawList* list, ImU32 tint, int passes );
bool screen_blur_fullscreen_smooth( ImDrawList* list, ImU32 tint, float amount );
/* amount 1 = 34 px radius ( menu blur ); tint multiplies + fades, rounding = corner radius */
bool screen_blur_rect_smooth( ImDrawList* list, ImVec2 min, ImVec2 max, ImU32 tint, float amount, float rounding );

/* lua render.blur of one paint: game thread fills it until swap_draw_data, render thread only reads it after */
struct screen_blur_batch_t {
	struct rect_t {
		ImVec2 m_min, m_max;
		ImU32 m_tint;
		float m_rounding;
	};
	std::vector< rect_t > m_rects;
	float m_strength = 0.f;
};
/* render thread: one blur ( blur_plan.h ), every rect drawn from it */
void screen_blur_rects( ImDrawList* list, const screen_blur_batch_t& batch );

enum class e_points_trick {
	edge_bug, fireman, jump_bug, head_ceiling,
	pixel_surf, texture_bug, air_stuck, wall_climb, edge_surf, edge_glide,
	pixel_surf_ride, texture_bug_ride, air_stuck_ride, wall_climb_ride, edge_surf_ride, edge_glide_ride
};
void points_on_trick( e_points_trick trick );
inline float g_trick_time = -1.f;
inline int g_trick_fired[ static_cast< int >( e_points_trick::pixel_surf_ride ) ]{ };
void points_draw( );

/* frame = smoothing (main thread), create_move = snap on disable, draw = arrow (end_scene).
   demo_angles rewrites what CPrediction::GetLocalViewAngles hands the demo recorder */
void fake_pov_frame( );
void fake_pov_create_move( );
void fake_pov_draw( );
void fake_pov_demo_angles( c_angle& angles );

/* rewrites the listen server's userinfo table (clients + demos + gotv). frame = paint_traverse
   (main thread = server thread, host_thread_mode 0). randomize = menu button. status = menu line */
void bot_names_frame( );
void bot_names_randomize( );
std::string bot_names_status( );
/* custom_names.cpp: your kill steps the name cycles (trigger = kill) */
void custom_names_on_kill( );
/* custom_names.cpp: slot's name as the engine had it before custom names patched it ("" = not seen yet) */
const char* player_list_real_name( int index );
/* custom_names.cpp: SayText (5) / SayText2 (6) carry the server's name string, not GetPlayerInfo: swap the sender's real
   name for the patched one. true = out holds the rewritten message */
bool custom_names_rewrite_chat( int type, const void* msg, int size, std::string& out );
/* steam name fetch thread alive; waited on before FreeLibrary */
inline std::atomic< bool > g_bot_names_fetching{ false };

/* rich presence thread ("botox" + map), started once at load; alive flag is waited on before unload */
void discord_rpc_start( );
/* main thread, frame_stage_notify start: hands the map to the rpc thread, which never calls the engine itself */
void discord_rpc_frame( );
inline std::atomic< bool > g_discord_rpc_alive{ false };

/* menu image box "browse": file dialog (+ freeimage.host upload) thread. cancel = eject closes dialog + aborts upload */
void image_pick_cancel( );
inline std::atomic< bool > g_image_pick_alive{ false };
/* gif/mascot box url downloads (spectator_list.cpp file_image_frame) in flight */
inline std::atomic< int > g_url_image_downloads{ 0 };

class c_base_entity;
c_base_entity* find_player_resource( );

struct player_list_entry_t {
	int m_user_id = 0;
	bool m_revive = false;
	bool m_ignore = false;
	bool m_only   = false;
	/* custom names alias (fpsoverlay names tab): shown instead of their name everywhere, "" = off */
	char m_name[ 64 ] = { };
};
inline player_list_entry_t g_player_list[ 65 ]{ };
struct player_info_t;
void player_list_stamp( int index, const player_info_t& info );
void player_list_save( int index, const player_info_t& info );
const player_list_entry_t* player_list_get( int index );
bool player_list_aim_allowed( int index );
