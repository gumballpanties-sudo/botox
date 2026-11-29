#include <mutex>
#include <shared_mutex>

#include "../../globals/includes/includes.h"
#include "../../hacks/chud_hud/chud_hud.h"
#include "../../hacks/entity_cache/entity_cache.h"
#include "../../hacks/mc_hud/mc_hud.h"
#include "../../hacks/cod4_hud/cod4_hud.h"
#include "../../hacks/urt_hud/urt_hud.h"
#include "../../hacks/gta_hud/gta_hud.h"
#include "../../hacks/misc/misc.h"
#include "../../hacks/misc/scaleform/image_cache.h"
#include "../../hacks/movement/movement.h"
#include "../../hacks/movement/movement_recorder.h"
#include "../../hacks/visuals/players/players.h"
#include "../../hacks/visuals/screen/color_correction.h"
#include "../../hacks/visuals/screen/frame_copy.h"
#include "../../hacks/visuals/screen/fx_compat.h"
#include "../../hacks/visuals/screen/rear_mirror.h"
#include "../../hacks/visuals/screen/reflections.h"
#include "../../hacks/visuals/screen/resolution_spoof.h"
#include "../../hacks/web/websurface.h"
#include "../../utilities/memory/va_ballast.h"
#include "../../utilities/memory/va_watch.h"
#include "../../utilities/perf/perf_watch.h"
#include "../hooks.h"
#include "flash_probe.h"

extern void botox_dbg_log( const char* fmt, ... );

void n_detoured_functions::draw_overlay_frame( IDirect3DDevice9* device )
{
	PERF_ZONE( zone_overlay );

	g_render.on_end_scene(
		/* custom huds under the cached esp + menu blur: they blur with the game, cheat panels don't */
		[ ]( ) {
			g_cod4_hud.on_end_scene( );
			g_urt_hud.on_end_scene( );
			g_gta_hud.on_end_scene( );
			g_mc_hud.on_end_scene( );
		},
		[ & ]( ) {
			g_movement.on_end_scene( );

			g_movement_recorder.on_end_scene( );

			Web_Present( device );

			g_rear_mirror.draw( );

			g_menu.on_end_scene( );
			g_misc.on_end_scene( );

			boot_screen_draw( );
		},
		device );
}

long __stdcall n_detoured_functions::end_scene( IDirect3DDevice9* device )
{
	static auto original      = g_hooks.m_end_scene.get_original< decltype( &n_detoured_functions::end_scene ) >( );
	static void* used_address = nullptr;

	/* unload: no frame, no passes. this thread made the textures, so it releases them here */
	const n_ctx::hook_scope_t hook_scope_guard;
	if ( g_ctx.m_unloading.load( std::memory_order_relaxed ) ) {
		g_hooks.release_render_resources( );

		return original( device );
	}

	if ( !used_address ) {
		constexpr int k_rejected_max = 8;
		static void* rejected[ k_rejected_max ]{ };
		static int rejected_count = 0;

		void* const caller = _ReturnAddress( );

		bool known = false;
		for ( int i = 0; i < rejected_count; ++i ) {
			if ( rejected[ i ] == caller ) {
				known = true;
				break;
			}
		}

		if ( !known ) {
			MEMORY_BASIC_INFORMATION memory_basic_information = { };

			VirtualQuery( caller, &memory_basic_information, sizeof( MEMORY_BASIC_INFORMATION ) );

			char module_name[ MAX_PATH ] = { };
			GetModuleFileName( static_cast< HMODULE >( memory_basic_information.AllocationBase ), module_name, MAX_PATH );

			if ( strstr( module_name, ( "gameoverlayrenderer.dll" ) ) )
				used_address = caller;
			else if ( rejected_count < k_rejected_max )
				rejected[ rejected_count++ ] = caller;
		}
	}

	if ( _ReturnAddress( ) != used_address )
		return original( device );

	s_overlay_frame_seen = true;

	return overlay_end_scene( device, original );
}

long n_detoured_functions::overlay_end_scene( IDirect3DDevice9* device, long( __stdcall* end_scene_fn )( IDirect3DDevice9* ) )
{
	struct perf_frame_guard_t {
		~perf_frame_guard_t( ) { n_perf::frame_end( ); }
	} perf_frame_guard;

	kill_effects_capture( device );

	g_resolution_spoof.on_end_scene( );

	const bool overlay_pass = g_resolution_spoof.wants_overlay_pass( );

	const bool boot   = boot_screen_active( );
	const bool graded = !boot && g_color_correction.wants_pass( );

	if ( !overlay_pass && !graded )
		draw_overlay_frame( device );

	long result = 0l;
	{
		PERF_ZONE( zone_end_scene );
		result = end_scene_fn( device );
	}

	flash_probe_sample( device, 0 );

	{
		PERF_ZONE( zone_screen_pass );

		bool corrected = false;
		if ( !boot )
			n_fx_compat::run( device, "cc", [ & ] { corrected = g_color_correction.on_end_scene_post( device ); } );

		if ( corrected )
			Web_RestoreOverColorCorr( device, g_color_correction.input_texture( ), g_color_correction.width( ),
			                          g_color_correction.height( ) );

		// last copy reader this frame: idle slots go
		n_frame_copy::trim( );
	}

	flash_probe_sample( device, 1 );

	if ( graded && !overlay_pass && SUCCEEDED( device->BeginScene( ) ) ) {
		draw_overlay_frame( device );
		device->EndScene( );
	}

	/* the NtAllocateVirtualMemory detour handed ballast back ( address space ran out once ): it can't log, this says it */
	static long s_rescues_seen = 0;
	if ( const long rescues = n_va_ballast::g_rescues.load( std::memory_order_acquire ); rescues != s_rescues_seen ) {
		s_rescues_seen = rescues;
		g_console.print< n_console::log_level::WARNING >(
			std::format( "OOM: address space full, gave back ballast ( {}/{} left ), ask {} kb {}{}", n_va_ballast::left( ), n_va_ballast::k_chunks,
		                 n_va_ballast::g_last_ask.load( ) >> 10, n_va_ballast::g_last_ok.load( ) ? "fit" : "still failed", n_va_watch::overlay_hint( ) )
				.c_str( ) );

		/* who asked: module+offset per frame. no loader name = manual mapped = botox */
		std::string asker;
		const int frames = n_va_ballast::g_ask_frames.load( std::memory_order_acquire );
		for ( int i = 0; i < frames; ++i ) {
			const auto address = reinterpret_cast< std::uintptr_t >( n_va_ballast::g_ask_stack[ i ] );
			MEMORY_BASIC_INFORMATION region{ };
			char path[ MAX_PATH ] = "?";
			if ( VirtualQuery( n_va_ballast::g_ask_stack[ i ], &region, sizeof( region ) ) && region.Type == MEM_IMAGE &&
			     !GetModuleFileNameA( static_cast< HMODULE >( region.AllocationBase ), path, sizeof( path ) ) )
				strcpy_s( path, "botox" );
			const char* const name = strrchr( path, '\\' );
			asker += std::format( " {}+0x{:x}", name ? name + 1 : path, address - reinterpret_cast< std::uintptr_t >( region.AllocationBase ) );
		}
		botox_dbg_log( "OOM ask %u kb from:%s", static_cast< unsigned >( n_va_ballast::g_last_ask.load( ) >> 10 ), asker.c_str( ) );
	}

	/* pressure before the oom: warn on each level change, botox's big asks read n_va_watch::level / room_for */
	static unsigned long long s_va_next = 0ull;
	static int s_va_level              = n_va_watch::level_ok;
	static bool s_ballast_dropped      = false;
	if ( const unsigned long long now = GetTickCount64( ); now >= s_va_next ) {
		const int level = n_va_watch::sample( );
		s_va_next       = now + ( level == n_va_watch::level_ok ? 1000ull : 250ull ); // map load eats 150 mb inside a second
		if ( level == n_va_watch::level_critical && n_va_ballast::left( ) ) {
			const int dropped = n_va_ballast::drop( );
			s_ballast_dropped = true;
			botox_dbg_log( "VA: critical, dropped %d ballast chunks ( %u mb ) for driver maps", dropped,
			               static_cast< unsigned >( ( dropped * n_va_ballast::k_chunk_bytes ) >> 20 ) );
		}
		if ( level != s_va_level ) {
			const unsigned free_mb = n_va_watch::g_free_mb.load( ), hole_mb = n_va_watch::g_hole_mb.load( );
			botox_dbg_log( "VA: level %d -> %d free=%u mb hole=%u mb", s_va_level, level, free_mb, hole_mb );
			if ( level > s_va_level )
				g_console.print< n_console::log_level::WARNING >(
					std::format( "memory: {} ( free {} mb, largest hole {} mb ){}{}",
				                 level == n_va_watch::level_critical ? "address space nearly full, crash likely on next map load" : "address space getting low",
				                 free_mb, hole_mb,
				                 level == n_va_watch::level_critical ? " - lua scripts can't grow, image loads refused" : " - fonts build lean",
				                 n_va_watch::overlay_hint( ) )
						.c_str( ) );
			else if ( level == n_va_watch::level_ok )
				g_console.print( std::format( "memory: room back ( free {} mb, largest hole {} mb )", free_mb, hole_mb ).c_str( ) );
			s_va_level = level;
		}
	}

	/* chunks leave only by detour rescue or critical drop; re-take only at level ok so a drop can't flip back into critical.
	   ponytail: stays short all session if game never gets back to ok, rescue room lost then */
	static unsigned long long s_rearm_next = 0ull;
	if ( ( s_rescues_seen > 0 || s_ballast_dropped ) && n_va_ballast::left( ) < n_va_ballast::k_chunks &&
	     n_va_watch::level( ) == n_va_watch::level_ok )
		if ( const unsigned long long now = GetTickCount64( ); now >= s_rearm_next ) {
			s_rearm_next = now + 3000ull;
			if ( n_va_ballast::rearm( ) )
				g_console.print( std::format( "OOM: room came back, ballast {}/{} again", n_va_ballast::left( ), n_va_ballast::k_chunks ).c_str( ) );
		}

	/* leak watch: one line per 8 mb of new private bytes; mem_due gates the locked counts */
	if ( n_perf::mem_due( ) ) {
		n_perf::mem_counts_t counts{ };

		{
			// game thread swaps this queue
			std::shared_lock< std::shared_mutex > draw_lock( g_render.m_mutex );

			counts.m_draw_data = g_render.m_thread_safe_draw_data.size( );
		}

		counts.m_players        = g_entity_cache.count( e_enumeration_type::type_players );
		counts.m_edicts         = g_entity_cache.count( e_enumeration_type::type_edicts );
		counts.m_damage_numbers = g_players.m_damage_numbers.size( );
		counts.m_kill_rows      = g_chud.m_kill_rows.size( );
		counts.m_chat_rows      = g_chud.m_chat_rows.size( );

		{
			std::lock_guard< std::mutex > image_lock( g_image_cache.m_lock );

			counts.m_image_cache = g_image_cache.m_state.size( );
		}

		counts.m_cubes = g_reflections.cube_texture_count( );

		n_perf::mem_tick( counts );
	}

	return result;
}
