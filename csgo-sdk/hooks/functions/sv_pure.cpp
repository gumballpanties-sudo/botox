#include "../../game/sdk/includes/includes.h"
#include "../../globals/includes/includes.h"
#include "../../globals/logger/logger.h"
#include "../hooks.h"
#include "../../hacks/visuals/old_mods.h"

namespace
{
	// any thread ( async loaders ): atomics only
	bool pure_off( )
	{
		return ( GET_VARIABLE( g_variables.m_pure_bypass, bool ) || g_old_mods.m_any_mounted.load( std::memory_order_relaxed ) ) &&
		       !GET_VARIABLE( g_variables.m_safe_mode, bool );
	}
}

int __fastcall n_detoured_functions::loose_files_allowed( void* ecx, void* edx )
{
	static auto original = g_hooks.m_loose_files_allowed.get_original< decltype( &n_detoured_functions::loose_files_allowed ) >( );
	HOOK_SCOPE_OR_BAIL( original( ecx, edx ) );

	if ( pure_off( ) )
		return 1;

	return original( ecx, edx );
}

void __cdecl n_detoured_functions::check_for_pure_server_whitelist( )
{
	static auto original = g_hooks.m_check_for_pure_server_whitelist.get_original< decltype( &n_detoured_functions::check_for_pure_server_whitelist ) >( );
	HOOK_SCOPE_OR_BAIL( original( ) );

	/* original turns on file hash reports: first batch leaves before create_move hooks send_net_msg, an old csgo vpk in it = kick */
	if ( pure_off( ) ) {
		botox_dbg_log( "PURE: whitelist skipped, no file hashes sent" );
		return;
	}

	original( );
}

char __stdcall n_detoured_functions::aaa_bypass( )
{
	static auto original = g_hooks.m_aaa_bypass.get_original< decltype( &n_detoured_functions::aaa_bypass ) >( );
	HOOK_SCOPE_OR_BAIL( original( ) );

	if ( GET_VARIABLE( g_variables.m_aaa_bypass, bool ) && !GET_VARIABLE( g_variables.m_safe_mode, bool ) )
		return true;

	return original( );
}
