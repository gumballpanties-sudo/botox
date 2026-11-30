#pragma once
/* botox: address space pressure, sampled ~1 s on va_watch_thread ( main.cpp; walk too slow for end_scene ). 32 bit csgo dies on tier0 OUT OF MEMORY ( free 100-220 mb, largest
   hole 0-15 mb at death, ref 11-21 / 11-22 ). va_ballast.h rescues the last asks; this sees it coming: warns, and botox's own big
   asks ( full font atlas, lua growth, lua images ) step back so the engine keeps the holes. tools/va_watch_check.py */
#ifndef WIN32_LEAN_AND_MEAN
#	define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#	define NOMINMAX
#endif
#include <windows.h>

#include <atomic>
#include <cstdint>

namespace n_va_watch
{
	enum e_level : int { level_ok = 0, level_low = 1, level_critical = 2 };

	/* mb. engine asks 16 mb blocks ( queued render memstack, dlmalloc, panorama ), so a hole under 32 is near the end */
	constexpr unsigned k_low_free = 384, k_low_hole = 48;
	constexpr unsigned k_crit_free = 192, k_crit_hole = 32;
	constexpr unsigned k_walk_below = 768; // free above this = no fragmentation death seen, skip the region walk
	constexpr std::uint64_t k_keep_hole = 32ull << 20; // room_for leaves the engine this much of the largest hole

	inline std::atomic< int > g_level{ level_ok };
	inline std::atomic< unsigned > g_free_mb{ ~0u };
	inline std::atomic< unsigned > g_hole_mb{ ~0u };

	/* pure: enter a level under either floor, leave only when both clear the floor by 25 % ( no flicker at the line ) */
	constexpr int classify( const unsigned free_mb, const unsigned hole_mb, const int prev )
	{
		const auto under = [ & ]( unsigned free_floor, unsigned hole_floor, bool sticky ) {
			if ( sticky ) {
				free_floor += free_floor / 4;
				hole_floor += hole_floor / 4;
			}
			return free_mb < free_floor || hole_mb < hole_floor;
		};
		if ( under( k_crit_free, k_crit_hole, prev >= level_critical ) )
			return level_critical;
		if ( under( k_low_free, k_low_hole, prev >= level_low ) )
			return level_low;
		return level_ok;
	}

	/* largest MEM_FREE range. one VirtualQuery per region ( thousands ), so only when free is short */
	inline unsigned largest_hole_mb( )
	{
		MEMORY_BASIC_INFORMATION region{ };
		std::uintptr_t cursor = 0, best = 0;
		while ( VirtualQuery( reinterpret_cast< void* >( cursor ), &region, sizeof( region ) ) ) {
			if ( region.State == MEM_FREE && region.RegionSize > best )
				best = region.RegionSize;
			const std::uintptr_t next = reinterpret_cast< std::uintptr_t >( region.BaseAddress ) + region.RegionSize;
			if ( next <= cursor )
				break;
			cursor = next;
		}
		return static_cast< unsigned >( best >> 20 );
	}

	/* any thread. returns the new level */
	inline int sample( )
	{
		MEMORYSTATUSEX ms{ };
		ms.dwLength = sizeof( ms );
		if ( !GlobalMemoryStatusEx( &ms ) )
			return g_level.load( );
		const unsigned free_mb = static_cast< unsigned >( ms.ullAvailVirtual >> 20 );
		const unsigned hole_mb = free_mb < k_walk_below ? largest_hole_mb( ) : free_mb;
		g_free_mb.store( free_mb, std::memory_order_relaxed );
		g_hole_mb.store( hole_mb, std::memory_order_relaxed );
		const int level = classify( free_mb, hole_mb, g_level.load( ) );
		g_level.store( level, std::memory_order_relaxed );
		return level;
	}

	inline int level( ) { return g_level.load( std::memory_order_relaxed ); }
	inline bool critical( ) { return level( ) >= level_critical; }

	/* a botox block of this size won't take the engine's last hole. sample age <= ~1 s */
	inline bool room_for( const std::uint64_t bytes )
	{
		return !critical( ) && bytes + k_keep_hole <= ( std::uint64_t( g_hole_mb.load( std::memory_order_relaxed ) ) << 20 );
	}

	/* game capture maps its frame buffers into csgo: ~150-175 mb of the 4 gb ( 11-21 dumps ) */
	inline const char* overlay_hint( )
	{
		return GetModuleHandleA( "DiscordHook.dll" )       ? " - discord overlay is in the game, turn it off"
		       : GetModuleHandleA( "graphics-hook32.dll" ) ? " - obs game capture is in the game, use display capture"
		       : GetModuleHandleA( "nvspcap.dll" )         ? " - nvidia overlay is in the game, turn it off"
		                                                   : "";
	}
} // namespace n_va_watch
