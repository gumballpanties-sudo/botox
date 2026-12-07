#include "../hooks.h"

#include "../../game/sdk/includes/includes.h"
#include "../../globals/includes/includes.h"
#include "../../hacks/chud_hud/chud_hud.h"
#include "../../hacks/mc_hud/mc_hud.h"
#include "../../hacks/misc/misc.h"
#include "../../hacks/cod4_hud/cod4_hud.h"
#include "../../hacks/urt_hud/urt_hud.h"
#include "../../hacks/gta_hud/gta_hud.h"
#include "../../hacks/movement/movement.h"
#include "../../hacks/movement/movement_recorder.h"
#include "../../hacks/web/websurface.h"

extern bool point_menu_is_opened( );

long __stdcall n_detoured_functions::wndproc( HWND window, unsigned int message, unsigned int wide_param, long long_param )
{
	/* read ONCE: on_release can restore the proc mid-message; CallWindowProcW( nullptr ) crashes */
	const WNDPROC old_wnd_proc = g_input.m_old_wnd_proc;

	const auto pass_to_game = [ & ]( ) -> long {
		return old_wnd_proc ? CallWindowProcW( old_wnd_proc, window, message, wide_param, long_param )
		                    : DefWindowProcW( window, message, wide_param, long_param );
	};

	const n_ctx::hook_scope_t hook_scope_guard;
	if ( g_ctx.m_unloading.load( std::memory_order_relaxed ) )
		return pass_to_game( );
	if ( g_movement_recorder.m_picker_open && g_render.m_initialised && ( message == WM_KEYDOWN || message == WM_KEYUP ) &&
	     ( wide_param == VK_UP || wide_param == VK_DOWN || wide_param == VK_RETURN || wide_param == VK_ESCAPE ) ) {
		if ( message == WM_KEYUP && g_input.is_key_down( wide_param ) ) {
			g_input.on_wndproc( message, wide_param, long_param );
			g_input.is_key_released( wide_param );
		}
		ImGui_ImplWin32_WndProcHandler( window, message, wide_param, long_param );
		return 1L;
	}

	n_cod4_hud::on_key( message, wide_param );
	n_urt_hud::on_key( message, wide_param );
	typing_bubbles_on_key( message, long_param );

	/* no hud line up = stock flow: g_input sees the messagemode opener too, else enter on a point never opens the popup.
	   before chat_on_key: chud's open line would block the down in keys_blocked( ) */
	const bool chat_was_open = g_mc_hud.m_chat_open || g_chud.m_chat_open || g_cod4_hud.m_chat_open || g_urt_hud.m_chat_open || g_gta_hud.m_chat_open;
	if ( !chat_was_open )
		g_input.on_wndproc( message, wide_param, long_param );

	const bool chat_input = g_mc_hud.chat_on_key( message, wide_param, long_param, g_menu.m_opened || point_menu_is_opened( ) ) ||
	                        g_chud.chat_on_key( message, wide_param, long_param, g_menu.m_opened || point_menu_is_opened( ) ) ||
	                        g_cod4_hud.chat_on_key( message, wide_param, long_param, g_menu.m_opened || point_menu_is_opened( ) ) ||
	                        g_urt_hud.chat_on_key( message, wide_param, long_param, g_menu.m_opened || point_menu_is_opened( ) ) ||
	                        g_gta_hud.chat_on_key( message, wide_param, long_param, g_menu.m_opened || point_menu_is_opened( ) );

	if ( chat_was_open && !chat_input )
		g_input.on_wndproc( message, wide_param, long_param );

	if ( g_input.is_key_released( g_menu.menu_key( ) ) )
		g_menu.m_opened = !g_menu.m_opened;

	const bool imgui_input = g_menu.m_opened || point_menu_is_opened( ) || g_movement_recorder.m_editor_open || g_movement_recorder.m_picker_open;

	g_interfaces.m_input_system->enable_input( !imgui_input );

	if ( g_render.m_initialised && imgui_input && ImGui_ImplWin32_WndProcHandler( window, message, wide_param, long_param ) )
		return 1L;

	if ( chat_input )
		return 1L;

	if ( !imgui_input && Web_OnInput( message, wide_param ) )
		return 0L;

	return pass_to_game( );
}