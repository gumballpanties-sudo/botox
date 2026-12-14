#include "../../globals/globals.h"
#include "../hooks.h"

#include "../../hacks/misc/chat_extras.h"

/* engine 0x101DCC60: ecx target, edx CCommand, one stack slot the caller pushes + pops itself ( never read ), plain ret.
   every say ends here: chat box, console, bind, own listen server.
   CCommand: argc +0, argv0 size +4, ArgS buffer +8, argv +0x408, source +0x508 ( 3 net client, 4 net server ) */
void* __fastcall n_detoured_functions::cmd_execute_command( int target, const unsigned char* command )
{
	static auto original = g_hooks.m_cmd_execute_command.get_original< decltype( &n_detoured_functions::cmd_execute_command ) >( );
	HOOK_SCOPE_OR_BAIL( original( target, command ) );

	if ( command && *reinterpret_cast< const int* >( command ) > 1 && *reinterpret_cast< const int* >( command + 0x508 ) < 3 ) {
		const int args_at = *reinterpret_cast< const int* >( command + 4 );
		if ( args_at > 0 && args_at < 512 &&
		     n_chat_extras::on_say( *reinterpret_cast< const char* const* >( command + 0x408 ), reinterpret_cast< const char* >( command + 8 + args_at ) ) )
			return nullptr;
	}

	return original( target, command );
}
