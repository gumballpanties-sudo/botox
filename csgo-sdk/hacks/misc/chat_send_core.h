#pragma once

/* "translate my own messages prefix", engine free half.
   same bytes in botox csgo / tf2 / css / cs2, test = csgo tools\chat_send_test.bat */

#include <cctype>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>

namespace n_chat_send
{
	/* server CheckChatText: text[ 127 ] = 0 with the open quote still in front */
	inline constexpr std::size_t k_line_bytes = 126;
	inline constexpr std::size_t k_max_parts  = 4;
	/* server CanSpeak eats a line < 0.66 s after the last one */
	inline constexpr std::uint64_t k_gap_ms = 800;
	/* slow reply: never lands in another server's chat */
	inline constexpr std::uint64_t k_stale_ms = 30000;

	inline std::string trim( const std::string& in )
	{
		std::size_t first = 0, last = in.size( );
		while ( first < last && static_cast< unsigned char >( in[ first ] ) <= ' ' )
			++first;
		while ( last > first && static_cast< unsigned char >( in[ last - 1 ] ) <= ' ' )
			--last;
		return in.substr( first, last - first );
	}

	/* 0 = not chat, 1 = say, 2 = say_team */
	inline int say_kind( const char* command )
	{
		std::string name;
		for ( ; command && *command && name.size( ) < 9; ++command )
			name += static_cast< char >( std::tolower( static_cast< unsigned char >( *command ) ) );
		return name == "say" ? 1 : name == "say_team" ? 2 : 0;
	}

	/* raw args of say ( quoted by the chat box, bare from a bind ) -> typed text */
	inline std::string unquote( const std::string& args )
	{
		std::string text = trim( args );
		if ( !text.empty( ) && text.front( ) == '"' ) {
			text.erase( 0, 1 );
			if ( !text.empty( ) && text.back( ) == '"' )
				text.pop_back( );
		}
		return trim( text );
	}

	/* "!t hello" -> "hello". "!t" never matches "!test" */
	inline bool strip_prefix( const std::string& text, const std::string& raw_prefix, std::string& out )
	{
		const std::string prefix = trim( raw_prefix );
		if ( prefix.empty( ) || text.size( ) <= prefix.size( ) || text.compare( 0, prefix.size( ), prefix ) )
			return false;
		if ( std::isalnum( static_cast< unsigned char >( prefix.back( ) ) ) && std::isalnum( static_cast< unsigned char >( text[ prefix.size( ) ] ) ) )
			return false;
		out = trim( text.substr( prefix.size( ) ) );
		return !out.empty( );
	}

	/* goes inside say "...": a quote from the web reply would end the string and run the rest as console commands */
	inline std::string clean( std::string text )
	{
		for ( char& c : text ) {
			if ( c == '"' )
				c = '\'';
			else if ( static_cast< unsigned char >( c ) < 0x20 || c == 0x7f )
				c = ' ';
		}
		return trim( text );
	}

	/* chat sized pieces, cut on a space, else on a utf-8 char edge */
	inline std::deque< std::string > split( std::string text )
	{
		std::deque< std::string > parts;
		while ( !text.empty( ) && parts.size( ) < k_max_parts ) {
			std::size_t cut = text.size( );
			if ( cut > k_line_bytes ) {
				cut = text.rfind( ' ', k_line_bytes );
				if ( cut == std::string::npos || cut < k_line_bytes / 2 ) {
					cut = k_line_bytes;
					while ( cut > 1 && ( static_cast< unsigned char >( text[ cut ] ) & 0xC0 ) == 0x80 )
						--cut;
				}
			}
			parts.push_back( trim( text.substr( 0, cut ) ) );
			text = trim( text.substr( cut ) );
		}
		return parts;
	}

	/* not locked: caller holds its own mutex */
	struct outbox_t {
		struct line_t {
			std::string m_text;
			bool m_team;
			std::uint64_t m_typed_ms;
		};

		std::deque< line_t > m_lines;
		std::uint64_t m_next_ms = 0;
		std::string m_sent; /* our last line: comes back through the hook, must pass */

		void push( const std::string& text, const bool team, const std::uint64_t typed_ms )
		{
			for ( auto& part : split( clean( text ) ) )
				m_lines.push_back( { part, team, typed_ms } );
		}

		/* "" = nothing due */
		std::string pop( const std::uint64_t now_ms )
		{
			while ( !m_lines.empty( ) && now_ms > m_lines.front( ).m_typed_ms + k_stale_ms )
				m_lines.pop_front( );
			if ( m_lines.empty( ) || now_ms < m_next_ms )
				return { };

			const line_t line = m_lines.front( );
			m_lines.pop_front( );
			m_next_ms = now_ms + k_gap_ms;
			m_sent    = line.m_text;
			return ( line.m_team ? "say_team \"" : "say \"" ) + line.m_text + "\"";
		}

		/* true = our hook swallows this say, `out` goes to the translator */
		bool take( const std::string& args, const std::string& prefix, std::string& out )
		{
			const std::string text = unquote( args );
			if ( !strip_prefix( text, prefix, out ) )
				return false;
			if ( text == m_sent ) {
				m_sent.clear( );
				return false;
			}
			return true;
		}
	};
} // namespace n_chat_send
