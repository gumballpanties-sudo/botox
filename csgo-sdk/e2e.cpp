#include <windows.h>
#include <winhttp.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>
#include "c:/Users/huber/Desktop/botox/csgo-sdk/dependencies/json/json.hpp"
#pragma comment( lib, "winhttp.lib" )
namespace n_media_player { struct impl_t { struct lyric_line_t { double m_start_ms; std::string m_text; }; }; }
namespace {
const nlohmann::json k_json_null{ };
std::string https_get( const wchar_t* host, const std::wstring& path, const std::string& body = { } )
	{
		std::string out{ };

		HINTERNET session = WinHttpOpen( L"botox", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0 );
		if ( !session )
			return out;

		WinHttpSetTimeouts( session, 5000, 5000, 10000, 10000 );

		HINTERNET connection = WinHttpConnect( session, host, INTERNET_DEFAULT_HTTPS_PORT, 0 );
		HINTERNET request    = connection ? WinHttpOpenRequest( connection, body.empty( ) ? L"GET" : L"POST", path.c_str( ), nullptr, WINHTTP_NO_REFERER,
		                                                        WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE )
		                                  : nullptr;

		const DWORD body_size = static_cast< DWORD >( body.size( ) );
		if ( request &&
		     WinHttpSendRequest( request, body.empty( ) ? WINHTTP_NO_ADDITIONAL_HEADERS : L"Content-Type: application/json", body.empty( ) ? 0 : static_cast< DWORD >( -1 ),
		                         body.empty( ) ? WINHTTP_NO_REQUEST_DATA : const_cast< char* >( body.data( ) ), body_size, body_size, 0 ) &&
		     WinHttpReceiveResponse( request, nullptr ) ) {
			DWORD status = 0, status_size = sizeof( status );

			if ( WinHttpQueryHeaders( request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size,
			                          WINHTTP_NO_HEADER_INDEX ) &&
			     status == 200 ) {
				char buffer[ 8192 ]{ };
				DWORD read = 0;

				while ( WinHttpReadData( request, buffer, sizeof( buffer ), &read ) && read && out.size( ) < 1024u * 1024u )
					out.append( buffer, read );
			}
		}

		if ( request )
			WinHttpCloseHandle( request );
		if ( connection )
			WinHttpCloseHandle( connection );
		WinHttpCloseHandle( session );

		return out;
	}
const nlohmann::json& child( const nlohmann::json& j, const char* key )
	{
		if ( !j.is_object( ) )
			return k_json_null;
		const auto it = j.find( key );
		return it != j.end( ) ? *it : k_json_null;
	}
std::string str_of( const nlohmann::json& j, const char* key )
	{
		const auto& value = child( j, key );
		return value.is_string( ) ? value.get< std::string >( ) : std::string{ };
	}
std::string runs_text( const nlohmann::json& j, const char* key )
	{
		const auto& runs = child( child( j, key ), "runs" );
		return runs.is_array( ) && !runs.empty( ) ? str_of( runs[ 0 ], "text" ) : std::string{ };
	}
nlohmann::json youtube_post( const wchar_t* endpoint, nlohmann::json body, nlohmann::json client )
	{
		client[ "hl" ]           = "en";
		body[ "context" ]        = { { "client", std::move( client ) } };
		return nlohmann::json::parse( https_get( L"www.youtube.com", std::wstring( endpoint ) + L"?prettyPrint=false",
		                                                    body.dump( -1, ' ', false, nlohmann::json::error_handler_t::replace ) ),
		                              nullptr, false );
	}
void find_videos( const nlohmann::json& node, std::vector< const nlohmann::json* >& out )
	{
		if ( out.size( ) >= 5 )
			return;

		if ( node.is_object( ) ) {
			if ( const auto& video = child( node, "videoRenderer" ); video.is_object( ) ) {
				out.push_back( &video );
				return;
			}
		}
		else if ( !node.is_array( ) )
			return;

		for ( const auto& item : node )
			find_videos( item, out );
	}
std::vector< n_media_player::impl_t::lyric_line_t > parse_json3( const std::string& body )
	{
		struct cue_t {
			double m_start, m_end;
			std::string m_text;
		};
		std::vector< cue_t > cues{ };

		const auto json    = nlohmann::json::parse( body, nullptr, false ); // own it: child( ) hands back a reference into it
		const auto& events = child( json, "events" );
		if ( !events.is_array( ) )
			return { };

		for ( const auto& event : events ) {
			const auto &start = child( event, "tStartMs" ), &length = child( event, "dDurationMs" ), &segs = child( event, "segs" );
			if ( !start.is_number( ) || !segs.is_array( ) )
				continue;

			std::string text{ };
			for ( const auto& seg : segs )
				text += str_of( seg, "utf8" );

			// ♪ isn't in the hud font, wrapped caption = one row
			for ( std::size_t at; ( at = text.find( "\xE2\x99\xAA" ) ) != std::string::npos; )
				text.erase( at, 3 );
			std::replace( text.begin( ), text.end( ), '\n', ' ' );
			text.erase( 0, text.find_first_not_of( ' ' ) );
			text.erase( text.find_last_not_of( ' ' ) + 1 );

			if ( text.empty( ) || ( text.front( ) == '[' && text.back( ) == ']' ) ) // "[♪♪♪]" / "[Music]" markers
				continue;

			const double from = start.get< double >( );
			cues.push_back( { from, from + ( length.is_number( ) ? length.get< double >( ) : 0.0 ), std::move( text ) } );
		}

		std::stable_sort( cues.begin( ), cues.end( ), [ ]( const auto& a, const auto& b ) { return a.m_start < b.m_start; } );

		// blank row in instrumental gaps, like lrc's empty lines ( short breaths between lines keep the last one )
		std::vector< n_media_player::impl_t::lyric_line_t > out{ };
		for ( std::size_t i = 0; i < cues.size( ); i++ ) {
			out.push_back( { cues[ i ].m_start, cues[ i ].m_text } );
			if ( i + 1 == cues.size( ) || cues[ i + 1 ].m_start > cues[ i ].m_end + 2000.0 )
				out.push_back( { cues[ i ].m_end, std::string{ } } );
		}
		return out;
	}
std::vector< std::size_t > caption_order( const nlohmann::json& renderer )
	{
		const auto& tracks = child( renderer, "captionTracks" );
		const std::size_t count = tracks.is_array( ) ? tracks.size( ) : 0;

		std::vector< std::size_t > out{ };
		const auto &audio = child( renderer, "audioTracks" ), &index = child( renderer, "defaultAudioTrackIndex" );
		if ( audio.is_array( ) && index.is_number_unsigned( ) && index.get< std::size_t >( ) < audio.size( ) ) {
			const auto& picks = child( audio[ index.get< std::size_t >( ) ], "captionTrackIndices" );
			if ( picks.is_array( ) )
				for ( const auto& pick : picks )
					if ( pick.is_number_unsigned( ) && pick.get< std::size_t >( ) < count && std::find( out.begin( ), out.end( ), pick.get< std::size_t >( ) ) == out.end( ) )
						out.push_back( pick.get< std::size_t >( ) );
		}

		for ( std::size_t i = 0; i < count; i++ )
			if ( std::find( out.begin( ), out.end( ), i ) == out.end( ) )
				out.push_back( i );
		return out;
	}
std::vector< n_media_player::impl_t::lyric_line_t > fetch_youtube_subs( const std::string& title, const std::string& artist, const long long total_ms,
	                                                                       const bool allow_auto )
	{
		const auto search = youtube_post( L"/youtubei/v1/search", { { "query", artist.empty( ) ? title : artist + ' ' + title } },
		                                  { { "clientName", "WEB" }, { "clientVersion", "2.20250101.00.00" } } );

		std::vector< const nlohmann::json* > videos{ };
		find_videos( search, videos );
		std::stable_partition( videos.begin( ), videos.end( ),
		                       [ & ]( const nlohmann::json* video ) { return runs_text( *video, "title" ) == title && runs_text( *video, "ownerText" ) == artist; } );

		int tries = 0;
		for ( const auto* video : videos ) {
			const std::string id = str_of( *video, "videoId" );
			if ( id.empty( ) )
				continue;
			if ( tries++ >= 3 )
				break;

			/* bot check is per client + video ( 12-01: ANDROID_VR / TVHTML5 "sign in to confirm you're not a bot", WEB / MWEB need a po token ):
			   first client that plays wins. one client per line, the check script reads them */
			const nlohmann::json k_player_clients[ ] = {
				{ { "clientName", "IOS" }, { "clientVersion", "20.10.4" }, { "deviceMake", "Apple" }, { "deviceModel", "iPhone16,2" }, { "osName", "iPhone" }, { "osVersion", "18.3.2.22D82" } },
				{ { "clientName", "ANDROID" }, { "clientVersion", "20.10.38" }, { "androidSdkVersion", 30 } },
			};

			nlohmann::json player{ };
			for ( const auto& client : k_player_clients ) {
				player = youtube_post( L"/youtubei/v1/player", { { "videoId", id } }, client );
				if ( str_of( child( player, "playabilityStatus" ), "status" ) == "OK" )
					break;
			}

			const long long length_ms = std::atoll( str_of( child( player, "videoDetails" ), "lengthSeconds" ).c_str( ) ) * 1000;
			if ( std::llabs( length_ms - total_ms ) > 3000 )
				continue;

			const auto& renderer = child( child( player, "captions" ), "playerCaptionsTracklistRenderer" );
			const auto& tracks   = child( renderer, "captionTracks" );
			const auto order     = caption_order( renderer );

			for ( int pass = 0; pass < ( allow_auto ? 2 : 1 ); pass++ ) {
				for ( const std::size_t at : order ) {
					const auto& track = tracks[ at ];
					std::string url   = str_of( track, "baseUrl" );
					constexpr std::string_view k_host = "https://www.youtube.com";
					if ( ( str_of( track, "kind" ) == "asr" ) != ( pass == 1 ) || url.compare( 0, k_host.size( ), k_host ) != 0 )
						continue;

					// baseUrl carries fmt=srv3 ( xml ): first fmt wins, so swap it
					if ( const auto fmt = url.find( "fmt=srv3" ); fmt != std::string::npos )
						url.replace( fmt, 8, "fmt=json3" );
					else
						url += "&fmt=json3";

					const std::string path = url.substr( k_host.size( ) );
					if ( auto lines = parse_json3( https_get( L"www.youtube.com", std::wstring( path.begin( ), path.end( ) ) ) ); !lines.empty( ) )
						return lines;
				}
			}
		}
		return { };
	}
}
int main( int argc, char** argv )
{
    SetConsoleOutputCP( CP_UTF8 );
    const auto lines = fetch_youtube_subs( argv[ 1 ], argv[ 2 ], std::atoll( argv[ 3 ] ), argv[ 4 ][ 0 ] == '1' );
    std::printf( "lines %zu\n", lines.size( ) );
    for ( size_t i = 0; i < lines.size( ) && i < 6; i++ ) std::printf( "  %.0f %s\n", lines[ i ].m_start_ms, lines[ i ].m_text.c_str( ) );
}
