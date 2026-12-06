#include "menu_internal.h"
#include "../../globals/fonts/fonts.h"
#include "../../globals/includes/includes.h"
#include "../../globals/logger/logger.h"
#include "../misc/misc.h"
#include "../misc/minesweeper.h"
#include "../misc/scaleform/scaleform.h"
#include "../chams/chams.h"
#include "../chud_hud/chud_hud.h"
#include "../movement/movement.h"
#include "../skins/skins.h"
#include "../visuals/players/esp_preview.h"
#include "../visuals/screen/color_curve.h"
#include "../visuals/screen/resolution_spoof.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <format>
#include <string>
#include <vector>

static const std::string& build_date_text( )
{
	static const std::string text = [ ]( ) -> std::string {
		static constexpr const char* months[ ] = { "jan", "feb", "mar", "apr", "may", "jun", "jul", "aug", "sep", "oct", "nov", "dec" };

		HMODULE module = nullptr;
		if ( GetModuleHandleExA( GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
		                         reinterpret_cast< LPCSTR >( &build_date_text ), &module ) ) {
			const auto dos = reinterpret_cast< const IMAGE_DOS_HEADER* >( module );
			if ( dos->e_magic == IMAGE_DOS_SIGNATURE ) {
				const auto nt = reinterpret_cast< const IMAGE_NT_HEADERS* >( reinterpret_cast< const std::uint8_t* >( module ) + dos->e_lfanew );
				std::tm local           = { };
				const std::time_t stamp = nt->FileHeader.TimeDateStamp;
				if ( nt->Signature == IMAGE_NT_SIGNATURE && localtime_s( &local, &stamp ) == 0 )
					return std::format( "{} {} {}", local.tm_mday, months[ local.tm_mon ], local.tm_year + 1900 );
			}
		}

		const std::string date = __DATE__;
		const int month        = static_cast< int >( std::string( "JanFebMarAprMayJunJulAugSepOctNovDec" ).find( date.substr( 0, 3 ) ) / 3 );
		return std::format( "{} {} {}", std::stoi( date.substr( 4, 2 ) ), months[ month ], date.substr( 7, 4 ) );
	}( );
	return text;
}

void modulation_row( const char* label, const std::uint32_t enable_variable, const std::uint32_t color_variable,
                            const std::uint32_t brightness_variable )
{
	ImGui::Checkbox( label, &GET_VARIABLE( enable_variable, bool ) );

	if ( !GET_VARIABLE( enable_variable, bool ) )
		return;

	char picker_id[ 64 ] = { }, slider_id[ 64 ] = { };
	std::snprintf( picker_id, sizeof( picker_id ), "##%s color picker", label );
	std::snprintf( slider_id, sizeof( slider_id ), "brightness##%s", label );

	ImGui::SameLine( );
	ImGui::ColorEdit4( picker_id, &GET_VARIABLE( color_variable, c_color ), color_picker_alpha_flags );

	ImGui::SliderFloat( slider_id, &GET_VARIABLE( brightness_variable, float ), 0.f, 400.f, "%.0f%%", ImGuiSliderFlags_AlwaysClamp );
}

void draw_color_correction_curves( )
{
	std::vector< float >* channels[ 4 ] = {
		&GET_VARIABLE( g_variables.m_color_correction_curve_points, std::vector< float > ),
		&GET_VARIABLE( g_variables.m_color_correction_curve_red_points, std::vector< float > ),
		&GET_VARIABLE( g_variables.m_color_correction_curve_green_points, std::vector< float > ),
		&GET_VARIABLE( g_variables.m_color_correction_curve_blue_points, std::vector< float > ),
	};

	n_color_curve::curve_t curves[ 4 ];
	for ( int channel = 0; channel < 4; channel++ )
		curves[ channel ] = n_color_curve::load( *channels[ channel ] );

	static constexpr ImU32 line_colors[ 4 ] = { IM_COL32( 220, 185, 85, 230 ), IM_COL32( 255, 80, 80, 230 ), IM_COL32( 80, 210, 80, 230 ),
		                                        IM_COL32( 80, 130, 255, 230 ) };
	static constexpr ImU32 dim_colors[ 4 ]  = { IM_COL32( 180, 150, 60, 80 ), IM_COL32( 200, 60, 60, 80 ), IM_COL32( 60, 170, 60, 80 ),
		                                        IM_COL32( 60, 100, 200, 80 ) };

	static const char* const labels[ 4 ] = { "master", "red", "green", "blue" };

	static int active_channel = 0;
	static int dragged_point  = -1;

	ImGui::Label( "curves" );

	const float row_width = ImGui::GetRowFrameWidth( );

	if ( ImGui::Combo( "channel##color correction curve", &active_channel, labels, 4 ) )
		dragged_point = -1;

	const float graph_height = row_width * 0.65f;
	const ImVec2 origin      = ImVec2( ImGui::GetRowFrameLeft( ), ImGui::GetCursorScreenPos( ).y );

	n_color_curve::curve_t& active = curves[ active_channel ];

	const auto to_screen = [ & ]( const float x, const float y ) {
		return ImVec2( origin.x + x * row_width, origin.y + ( 1.f - y ) * graph_height );
	};

	ImGui::InvisibleButton( "##color correction curve", ImVec2( row_width, graph_height ) );

	const bool hovered = ImGui::IsItemHovered( );
	const ImVec2 mouse = ImGui::GetMousePos( );
	const float mouse_x = ( mouse.x - origin.x ) / row_width;
	const float mouse_y = 1.f - ( mouse.y - origin.y ) / graph_height;

	// one hit test drives grab, add and remove, so they never disagree on the point under the mouse
	int hit            = -1;
	float hit_distance = FLT_MAX;
	for ( int i = 0; i < active.m_count; i++ ) {
		const ImVec2 point   = to_screen( active.m_x[ i ], active.m_y[ i ] );
		const float distance = ImSqrt( ImLengthSqr( ImVec2( mouse.x - point.x, mouse.y - point.y ) ) );
		if ( distance < hit_distance ) {
			hit_distance = distance;
			hit          = i;
		}
	}

	const bool on_point = hovered && hit_distance <= 11.f;
	bool changed        = false;

	const bool active_item = ImGui::IsItemActive( );

	if ( active_item && ImGui::IsMouseClicked( ImGuiMouseButton_Left ) )
		dragged_point = on_point ? hit : n_color_curve::add_point( active, mouse_x, mouse_y );

	if ( active_item && dragged_point >= 0 && dragged_point < active.m_count && ImGui::IsMouseDown( ImGuiMouseButton_Left ) ) {
		n_color_curve::move_point( active, dragged_point, mouse_x, mouse_y );
		changed = true;
	}

	if ( !active_item || !ImGui::IsMouseDown( ImGuiMouseButton_Left ) )
		dragged_point = -1;

	if ( on_point && ImGui::IsMouseClicked( ImGuiMouseButton_Right ) ) {
		n_color_curve::remove_point( active, hit );
		dragged_point = -1;
		hit           = -1;
		changed       = true;
	}

	if ( changed )
		n_color_curve::store( active, *channels[ active_channel ] );

	ImDrawList* draw_list = ImGui::GetWindowDrawList( );

	const ImVec2 bottom_right = ImVec2( origin.x + row_width, origin.y + graph_height );

	draw_list->AddRectFilled( origin, bottom_right, IM_COL32( 14, 14, 18, 220 ), 4.f );
	draw_list->AddRect( origin, bottom_right, IM_COL32( 65, 65, 75, 200 ), 4.f );

	for ( int i = 1; i < 4; i++ ) {
		const float x = origin.x + row_width * i * 0.25f;
		const float y = origin.y + graph_height * i * 0.25f;

		draw_list->AddLine( ImVec2( x, origin.y ), ImVec2( x, bottom_right.y ), IM_COL32( 45, 45, 55, 130 ) );
		draw_list->AddLine( ImVec2( origin.x, y ), ImVec2( bottom_right.x, y ), IM_COL32( 45, 45, 55, 130 ) );
	}

	draw_list->AddLine( ImVec2( origin.x, bottom_right.y ), ImVec2( bottom_right.x, origin.y ), IM_COL32( 55, 55, 70, 160 ) );

	static constexpr int segments = 96;
	ImVec2 line[ segments + 1 ];

	for ( int pass = 0; pass < 2; pass++ ) {
		for ( int channel = 0; channel < 4; channel++ ) {
			const bool selected = channel == active_channel;
			if ( selected != ( pass == 1 ) || ( !selected && n_color_curve::is_identity( curves[ channel ] ) ) )
				continue;

			for ( int i = 0; i <= segments; i++ ) {
				const float x = static_cast< float >( i ) / segments;
				line[ i ]     = to_screen( x, n_color_curve::evaluate( curves[ channel ], x ) );
			}

			draw_list->AddPolyline( line, segments + 1, selected ? line_colors[ channel ] : dim_colors[ channel ], ImDrawFlags_None,
			                        selected ? 1.5f : 1.f );
		}
	}

	for ( int i = 0; i < active.m_count; i++ ) {
		const ImVec2 point = to_screen( active.m_x[ i ], active.m_y[ i ] );
		const bool lit     = dragged_point == i || ( on_point && hit == i );

		draw_list->AddCircleFilled( point, 4.5f, lit ? IM_COL32( 255, 255, 255, 255 ) : line_colors[ active_channel ] );
		draw_list->AddCircle( point, 4.5f, IM_COL32( 255, 255, 255, 140 ) );
	}

	ImGui::Dummy( ImVec2( row_width, 2.f ) );

	if ( dragged_point >= 0 && dragged_point < active.m_count )
		ImGui::TextDisabled( "%s   in %3d   out %3d", labels[ active_channel ], static_cast< int >( active.m_x[ dragged_point ] * 255.f + 0.5f ),
		                     static_cast< int >( active.m_y[ dragged_point ] * 255.f + 0.5f ) );
	else if ( hovered )
		ImGui::TextDisabled( "left add / drag, right remove" );
	else
		ImGui::TextDisabled( "%s   %d points", labels[ active_channel ], active.m_count );

	if ( ImGui::Button( "reset channel##color correction curve", ImVec2( -1.f, 15.f ) ) )
		channels[ active_channel ]->assign( n_color_curve::config_size, -1.f );

	if ( ImGui::Button( "reset curves##color correction curve", ImVec2( -1.f, 15.f ) ) ) {
		for ( auto* channel : channels )
			channel->assign( n_color_curve::config_size, -1.f );
	}
}

void reset_color_correction( )
{
	GET_VARIABLE( g_variables.m_color_correction_exposure, float )         = 0.f;
	GET_VARIABLE( g_variables.m_color_correction_red, float )              = 1.f;
	GET_VARIABLE( g_variables.m_color_correction_green, float )            = 1.f;
	GET_VARIABLE( g_variables.m_color_correction_blue, float )             = 1.f;
	GET_VARIABLE( g_variables.m_color_correction_hue, float )              = 0.f;
	GET_VARIABLE( g_variables.m_color_correction_saturation, float )       = 1.f;
	GET_VARIABLE( g_variables.m_color_correction_contrast, float )         = 1.f;
	GET_VARIABLE( g_variables.m_color_correction_temperature, float )      = 0.f;
	GET_VARIABLE( g_variables.m_color_correction_levels_in_black, float )  = 0.f;
	GET_VARIABLE( g_variables.m_color_correction_levels_in_white, float )  = 1.f;
	GET_VARIABLE( g_variables.m_color_correction_levels_gamma, float )     = 1.f;
	GET_VARIABLE( g_variables.m_color_correction_levels_out_black, float ) = 0.f;
	GET_VARIABLE( g_variables.m_color_correction_levels_out_white, float ) = 1.f;
	GET_VARIABLE( g_variables.m_color_correction_highlights, float )       = 0.f;
	GET_VARIABLE( g_variables.m_color_correction_shadows, float )          = 0.f;

	GET_VARIABLE( g_variables.m_color_correction_curve_points, std::vector< float > ).assign( n_color_curve::config_size, -1.f );
	GET_VARIABLE( g_variables.m_color_correction_curve_red_points, std::vector< float > ).assign( n_color_curve::config_size, -1.f );
	GET_VARIABLE( g_variables.m_color_correction_curve_green_points, std::vector< float > ).assign( n_color_curve::config_size, -1.f );
	GET_VARIABLE( g_variables.m_color_correction_curve_blue_points, std::vector< float > ).assign( n_color_curve::config_size, -1.f );
}

void chams_dropdown( const char* label, const std::uint32_t layers_variable, const std::uint32_t colors_variable, const std::uint32_t dark_colors_variable )
{
	auto& slots  = GET_VARIABLE( layers_variable, std::vector< int > );
	auto& colors = GET_VARIABLE( colors_variable, std::vector< c_color > );
	auto& darks  = GET_VARIABLE( dark_colors_variable, std::vector< c_color > );

	const int max_slots = static_cast< int >( std::min( { slots.size( ), colors.size( ), darks.size( ) } ) );

	int used = 0;
	for ( int i = 0; i < max_slots; i++ ) {
		if ( slots[ i ] >= 0 && slots[ i ] < n_chams::chams_material_max )
			used = i + 1;
	}

	/* stack buffer: rebuilt every frame, never longer than all names once */
	char preview[ 192 ] = "none";
	int written         = 0;

	for ( int i = 0; i < used; i++ ) {
		const int printed =
			std::snprintf( preview + written, sizeof( preview ) - written, written ? ", %s" : "%s", n_chams::material_names[ slots[ i ] ] );

		if ( printed <= 0 )
			break;

		written += printed;

		if ( written >= static_cast< int >( sizeof( preview ) ) - 1 )
			break;
	}

	if ( !ImGui::BeginCombo( label, preview ) )
		return;

	for ( int material = 0; material < n_chams::chams_material_max; material++ ) {
		int slot = -1;
		for ( int i = 0; i < used; i++ ) {
			if ( slots[ i ] == material ) {
				slot = i;
				break;
			}
		}

		// same ##id either way: toggling must not change the item id
		char text[ 64 ] = { };
		if ( slot >= 0 )
			std::snprintf( text, sizeof( text ), "%i. %s##chams%i", slot + 1, n_chams::material_names[ material ], material );
		else
			std::snprintf( text, sizeof( text ), "%s##chams%i", n_chams::material_names[ material ], material );

		const bool toggled =
		    ImGui::Selectable( text, slot >= 0, ImGuiSelectableFlags_DontClosePopups | ImGuiSelectableFlags_AllowItemOverlap );

		ImGui::SetItemAllowOverlap( );

		if ( slot >= 0 ) {
			const ImVec2 next_position = ImGui::GetCursorPos( );

			ImGui::SameLine( );

			char color_id[ 96 ] = { };
			std::snprintf( color_id, sizeof( color_id ), "##chams color%s%s", label, n_chams::material_names[ material ] );

			// two tone: lit side swatch left (slot 1), shadow side right (slot 0)
			const bool two_tone = material == n_chams::chams_material_two_tone;

			ImGui::ColorEdit4( color_id, &colors[ slot ], color_picker_alpha_flags, two_tone ? 1 : 0 );

			if ( two_tone ) {
				ImGui::SameLine( );

				char dark_id[ 96 ] = { };
				std::snprintf( dark_id, sizeof( dark_id ), "##chams dark color%s%s", label, n_chams::material_names[ material ] );

				ImGui::ColorEdit4( dark_id, &darks[ slot ], color_picker_alpha_flags, 0 );
			}

			ImGui::SetCursorPos( next_position );
		}

		if ( toggled ) {
			if ( slot >= 0 ) {
				for ( int i = slot; i < max_slots - 1; i++ ) {
					slots[ i ]  = slots[ i + 1 ];
					colors[ i ] = colors[ i + 1 ];
					darks[ i ]  = darks[ i + 1 ];
				}

				slots[ max_slots - 1 ] = -1;
			} else if ( used < max_slots ) {
				slots[ used ]  = material;
				colors[ used ] = c_color( 255, 255, 255, 255 );
				darks[ used ]  = c_color( 0, 0, 0, 255 );
			}

			ImGui::EndCombo( );
			return;
		}
	}

	ImGui::EndCombo( );
}

void save_popup( const char* str_id, bool& open, const ImVec2& window_size, const std::function< void( ) >& fn )
{
	if ( !open )
		return;

	ImGuiContext& g         = *GImGui;
	const ImGuiStyle& style = g.Style;

	const auto window = g.CurrentWindow;

	const auto hashed_str_id = ImHashStr( str_id );
	const auto text_size     = g_render.menu_font( true )->CalcTextSizeA(
        g_render.menu_font( true )->FontSize, FLT_MAX, 0.f, str_id );

	const ImColor accent_color = ImGui::GetColorU32( ImGuiCol_::ImGuiCol_Accent );

	// open once per request; click away closes it -> drop request, no reopen at mouse
	const ImGuiID shown_id = ImGui::GetID( str_id );
	ImGuiStorage* storage  = ImGui::GetStateStorage( );
	if ( !storage->GetBool( shown_id ) ) {
		ImGui::OpenPopup( str_id );
		storage->SetBool( shown_id, true );
	}

	ImGui::SetNextWindowSize( window_size );

	if ( !ImGui::BeginPopup( str_id ) ) {
		open = false;
		storage->SetBool( shown_id, false );
		return;
	}

	g_menu.popup_live( ImGui::GetCurrentWindow( )->ID );

	{
		const auto draw_list = ImGui::GetWindowDrawList( );

		const ImVec2 position = ImGui::GetWindowPos( ), size = ImGui::GetWindowSize( );

		auto text_animation = ImAnimationHelper( hashed_str_id, ImGui::GetIO( ).DeltaTime );

		ImGui::PushClipRect( ImVec2( position ), ImVec2( position.x + size.x, position.y + 20.f ), false );

		draw_list->AddRectFilled( ImVec2( position ), ImVec2( position.x + size.x, position.y + 20.f ), ImGui::GetColorU32( ImGuiCol_MenuBand ),
		                          g.Style.WindowRounding - 2.f, ImDrawFlags_RoundCornersTop );

		ImGui::PopClipRect( );

		ImGui::PushClipRect( position, ImVec2( position.x + size.x, position.y + size.y ), false );
		draw_list->AddRect( position, ImVec2( position.x + size.x, position.y + size.y ), ImGui::GetColorU32( ImGuiCol_MenuOutline ), g.Style.WindowRounding - 2.f );

		text_animation.Update( ImGui::IsMouseHoveringRect( position, ImVec2( position.x + size.x, position.y + size.y ) ) ? 3.f : -2.f, 1.f, 0.5f,
		                       1.f );

		ImGui::PopClipRect( );

		const ImColor text_color = ImGui::GetColorU32( ImGuiCol_Text );

		draw_list->AddText(
			g_render.menu_font( true ), g_render.menu_font( true )->FontSize,
			ImVec2( position.x + ( size.x - text_size.x ) / 2.f, position.y + ( 20.f - text_size.y ) / 2.f ),
			ImColor( text_color.Value.x, text_color.Value.y, text_color.Value.z, text_color.Value.w * text_animation.AnimationData->second ),
			str_id );

		RenderFadedGradientLine( draw_list, ImVec2( position.x, position.y + 20.f ), ImVec2( size.x, 1.f ),
		                         ImColor( accent_color.Value.x, accent_color.Value.y, accent_color.Value.z ) );

		ImGui::SetCursorPosY( ImGui::GetCursorPosY( ) + 20.f );

		fn( );

		if ( !open ) {
			ImGui::CloseCurrentPopup( );
			storage->SetBool( shown_id, false );
		}

		ImGui::EndPopup( );
	}
}

/* search results: a page's own columns + groups collapse into the result group it is drawn in */
static bool s_menu_flat = false;

void menu_columns_begin( )
{
	if ( s_menu_flat )
		return;

	const float width = ImFloor( ( ImGui::GetContentRegionAvail( ).x - ImGui::GetStyle( ).ItemSpacing.x ) / 2.f );
	ImGui::BeginChild( "left column", ImVec2( width, ImGui::GetContentRegionAvail( ).y - menu_bottom_band_height ), false, ImGuiWindowFlags_NoBackground,
	                   false );
}

void menu_columns_next( )
{
	if ( s_menu_flat )
		return;

	ImGui::EndChild( );
	ImGui::SameLine( );
	ImGui::BeginChild( "right column", ImVec2( 0.f, ImGui::GetContentRegionAvail( ).y - menu_bottom_band_height ), false, ImGuiWindowFlags_NoBackground,
	                   false );
}

void menu_columns_end( )
{
	if ( !s_menu_flat )
		ImGui::EndChild( );
}

bool menu_group_begin( const char* name )
{
	if ( s_menu_flat ) {
		ImGui::PushID( name );
		return true;
	}

	const float height = ImGui::GetStateStorage( )->GetFloat( ImGui::GetID( name ), 40.f );
	return ImGui::BeginChild( name, ImVec2( 0.f, height ), true, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse, true );
}

void menu_group_end( )
{
	if ( s_menu_flat ) {
		ImGui::PopID( );
		return;
	}

	ImGuiWindow* const group = ImGui::GetCurrentWindow( );

	/* clipped group skips items, its cursor never moves: keep the old height */
	if ( !group->SkipItems )
		group->ParentWindow->StateStorage.SetFloat(
			group->ChildId, ImMax( group->DC.CursorMaxPos.y - group->DC.CursorStartPos.y + group->WindowPadding.y * 2.f, 1.f ) );

	ImGui::EndChild( );
}

constexpr float menu_anim_duration = 0.12f;

static bool menu_owns_window( ImGuiWindow* window, ImGuiWindow* root )
{
	for ( int depth = 0; window && depth < 32; ++depth, window = window->ParentWindow ) {
		if ( window == root )
			return true;
	}

	return false;
}

void n_menu::impl_t::popup_live( ImGuiID window_id )
{
	for ( popup_fade_t& popup : this->m_popups ) {
		if ( popup.m_window_id == window_id ) {
			popup.m_live = true;
			return;
		}
	}

	this->m_popups.push_back( { window_id, 0.f, true, nullptr } );
}

static bool window_drawn( const ImGuiWindow* window )
{
	return window && window->Active && !window->Hidden && window->DrawList;
}

float n_menu::impl_t::fade_draw_lists( ImVector< ImDrawList* >& out, ImVector< faded_list_t >& popups )
{
	out.resize( 0 );
	popups.resize( 0 );

	ImGuiWindow* root = ImGui::FindWindowByName( ( "botox-ui" ) );

	/* popups: 2x the menu speed; drawn = copy list as ghost, closed = ghost fades out */
	const float step  = ImMin( ImGui::GetIO( ).DeltaTime, 1.f / 30.f ) / ( menu_anim_duration * 0.5f );
	const bool shown  = this->m_anim_progress > 0.f && window_drawn( root );

	for ( int i = 0; i < this->m_popups.Size; ) {
		popup_fade_t& popup = this->m_popups[ i ];
		ImGuiWindow* window = ImGui::FindWindowByID( popup.m_window_id );

		if ( shown && popup.m_live && window_drawn( window ) ) {
			popup.m_alpha = ImMin( popup.m_alpha + step, 1.f );

			if ( !popup.m_ghost )
				popup.m_ghost = IM_NEW( ImDrawList )( window->DrawList->_Data );

			popup.m_ghost->CmdBuffer = window->DrawList->CmdBuffer;
			popup.m_ghost->IdxBuffer = window->DrawList->IdxBuffer;
			popup.m_ghost->VtxBuffer = window->DrawList->VtxBuffer;
			popup.m_ghost->Flags     = window->DrawList->Flags;
			popup.m_ghost_tex_gen    = ImGui_ImplDX9_FontTextureGeneration( );
		} else if ( !shown || !popup.m_live )
			popup.m_alpha = shown ? popup.m_alpha - step : 0.f;

		/* live but hidden = imgui auto-fit frame, hold at 0 */
		if ( popup.m_alpha <= 0.f && !( shown && popup.m_live ) ) {
			if ( popup.m_ghost )
				IM_DELETE( popup.m_ghost );

			this->m_popups.erase( this->m_popups.Data + i );
			continue;
		}

		++i;
	}

	const float opacity = ImClamp( GET_VARIABLE( g_variables.m_menu_opacity, int ), 50, 100 ) / 100.f;

	/* !shown already emptied m_popups above */
	if ( !shown || ( this->m_anim_progress >= 0.999f && this->m_popups.empty( ) && opacity >= 1.f ) )
		return 1.f;

	const float menu_fade = ImSaturate( this->m_anim_progress ) * opacity;

	ImGuiWindow* web          = ImGui::FindWindowByName( "Web##websurf" );
	ImGuiWindow* minesweeper  = ImGui::FindWindowByName( Minesweeper_WindowName( ) );
	ImGuiWindow* esp_preview  = ImGui::FindWindowByName( "botox-esp-preview" );

	ImGuiContext& g = *GImGui;

	for ( ImGuiWindow* window : g.Windows ) {
		if ( !window->Active || window->Hidden ||
		     !( menu_owns_window( window, root ) || ( web && menu_owns_window( window, web ) ) ||
		        ( minesweeper && menu_owns_window( window, minesweeper ) ) || ( esp_preview && menu_owns_window( window, esp_preview ) ) ) )
			continue;

		ImDrawList* list = window->DrawList;

		if ( !list || out.contains( list ) )
			continue;

		const popup_fade_t* owner = nullptr;

		for ( const popup_fade_t& popup : this->m_popups ) {
			if ( popup.m_live && menu_owns_window( window, ImGui::FindWindowByID( popup.m_window_id ) ) )
				owner = &popup;
		}

		if ( owner )
			popups.push_back( { list, menu_fade * owner->m_alpha } );
		else
			out.push_back( list );
	}

	for ( popup_fade_t& popup : this->m_popups ) {
		/* a font / dpi atlas swap since the copy ( config load from this very popup reloads fonts ) freed the ghost's
		   texture: drawing it rebinds a dead d3d texture = double free, c0000374. drop it, the fade just ends */
		if ( popup.m_ghost && popup.m_ghost_tex_gen != ImGui_ImplDX9_FontTextureGeneration( ) )
			IM_DELETE( std::exchange( popup.m_ghost, nullptr ) );

		if ( !popup.m_live && popup.m_ghost )
			popups.push_back( { popup.m_ghost, menu_fade * popup.m_alpha } );

		popup.m_live = false;
	}

	return menu_fade;
}

/* boot screen blur on the background list, fades at the menu's speed. samples the backbuffer when its callback replays,
   so only what the list drew before this call blurs: game, cod4 + mc hud, esp. cheat panels after it stay sharp.
   once per imgui frame: the queued call (draw_cached_data) wins, on_end_scene's call is the fallback */
void n_menu::impl_t::draw_background_blur( )
{
	static int drawn_frame = -1;
	if ( std::exchange( drawn_frame, ImGui::GetFrameCount( ) ) == ImGui::GetFrameCount( ) )
		return;

	static float fade = 0.f;

	const float step = ImMin( ImGui::GetIO( ).DeltaTime, 1.f / 30.f ) / menu_anim_duration;
	const bool want  = this->m_opened && GET_VARIABLE( g_variables.m_menu_blur, bool );
	fade             = g_ctx.m_eject_requested ? 0.f : ImClamp( fade + ( want ? step : -step ), 0.f, 1.f );

	if ( fade <= 0.f )
		return;

	ImDrawList* const list = ImGui::GetBackgroundDrawList( );
	const float amount     = ImClamp( GET_VARIABLE( g_variables.m_menu_blur_amount, float ), 0.f, 100.f ) / 100.f;
	const float darken     = ImClamp( GET_VARIABLE( g_variables.m_menu_blur_darken, float ), 0.f, 100.f ) / 100.f;

	screen_blur_fullscreen_smooth( list, IM_COL32( 255, 255, 255, static_cast< int >( fade * 255.f + 0.5f ) ), amount );
	if ( darken > 0.f )
		list->AddRectFilled( ImVec2( 0.f, 0.f ), ImVec2( g_ctx.m_width, g_ctx.m_height ),
		                     IM_COL32( 0, 0, 0, static_cast< int >( darken * fade * 255.f + 0.5f ) ) );
}

const menu_style_t k_menu_styles[ ] = {
	{ "default", IM_COL32( 10, 10, 10, 255 ), IM_COL32( 25, 25, 25, 255 ), IM_COL32( 15, 15, 15, 255 ), IM_COL32( 25, 25, 25, 255 ),
	  IM_COL32( 50, 50, 50, 100 ), IM_COL32( 50, 50, 50, 255 ), IM_COL32( 20, 20, 20, 255 ), IM_COL32( 255, 255, 255, 255 ),
	  IM_COL32( 128, 128, 128, 255 ), 5.f, 2.f, 3.f, e_font_names::font_name_verdana_11, e_font_names::font_name_verdana_bd_11 },
	{ "kamibebra", IM_COL32( 13, 13, 13, 255 ), IM_COL32( 16, 16, 16, 255 ), IM_COL32( 13, 13, 13, 255 ), IM_COL32( 16, 16, 16, 255 ),
	  IM_COL32( 33, 33, 33, 255 ), IM_COL32( 11, 11, 11, 255 ), IM_COL32( 13, 13, 13, 255 ), IM_COL32( 200, 200, 200, 255 ),
	  IM_COL32( 150, 150, 150, 255 ), 6.f, 4.f, 6.f, e_font_names::font_name_kamibebra_13, e_font_names::font_name_kamibebra_bold_13 },
	/* clarity v2 screenshot px: window 9 r5, group 13 + 31 line r3 ( title on group bg, band = child ), checkbox / search 23 + 31
	   r2, text 221 ( unchecked label = 221 @ .5 on 13 = 117 ) */
	{ "clarity v2", IM_COL32( 9, 9, 9, 255 ), IM_COL32( 13, 13, 13, 255 ), IM_COL32( 13, 13, 13, 255 ), IM_COL32( 23, 23, 23, 255 ),
	  IM_COL32( 31, 31, 31, 255 ), IM_COL32( 31, 31, 31, 255 ), IM_COL32( 13, 13, 13, 255 ), IM_COL32( 221, 221, 221, 255 ),
	  IM_COL32( 117, 117, 117, 255 ), 5.f, 2.f, 3.f, e_font_names::font_name_clarity_inter_semibold_14,
	  e_font_names::font_name_clarity_inter_bold_15, false, false, true },
	{ "lobotomy v1", IM_COL32( 15, 15, 15, 255 ), IM_COL32( 13, 13, 13, 255 ), IM_COL32( 15, 15, 15, 255 ), IM_COL32( 13, 13, 13, 255 ),
	  IM_COL32( 30, 30, 30, 255 ), IM_COL32( 30, 30, 30, 255 ), IM_COL32( 15, 15, 15, 255 ), IM_COL32( 255, 255, 255, 255 ),
	  IM_COL32( 200, 200, 200, 255 ), 0.f, 0.f, 0.f, e_font_names::font_name_menu_tahoma_9, e_font_names::font_name_menu_tahoma_bd_9 },
	{ "lobotomy v2", IM_COL32( 7, 7, 7, 255 ), IM_COL32( 10, 10, 10, 255 ), IM_COL32( 10, 10, 10, 255 ), IM_COL32( 25, 25, 25, 255 ),
	  IM_COL32( 25, 25, 25, 255 ), IM_COL32( 25, 25, 25, 255 ), IM_COL32( 7, 7, 7, 255 ), IM_COL32( 255, 255, 255, 255 ),
	  IM_COL32( 180, 180, 180, 255 ), 6.f, 2.f, 4.f, e_font_names::font_name_lobotomy_13, e_font_names::font_name_lobotomy_bold_13 },
	{ "dna", IM_COL32( 9, 9, 9, 240 ), IM_COL32( 9, 9, 9, 240 ), IM_COL32( 20, 20, 20, 153 ), IM_COL32( 13, 13, 13, 255 ),
	  IM_COL32( 26, 26, 26, 178 ), IM_COL32( 255, 255, 255, 8 ), IM_COL32( 20, 20, 20, 255 ), IM_COL32( 242, 242, 242, 255 ),
	  IM_COL32( 77, 77, 77, 217 ), 4.f, 2.f, 4.f, e_font_names::font_name_dna_montserrat_15, e_font_names::font_name_dna_pt_root_bold_15 },
	{ "gamesense", IM_COL32( 20, 20, 20, 255 ), IM_COL32( 12, 12, 12, 255 ), IM_COL32( 23, 23, 23, 255 ), IM_COL32( 35, 35, 35, 255 ),
	  IM_COL32( 10, 10, 10, 255 ), IM_COL32( 10, 10, 10, 255 ), IM_COL32( 23, 23, 23, 255 ), IM_COL32( 205, 205, 205, 255 ),
	  IM_COL32( 120, 120, 120, 255 ), 0.f, 0.f, 0.f, e_font_names::font_name_verdana_11, e_font_names::font_name_verdana_bd_11, true },
	/* primordial.bin menu: frame 41 r9 ( header + 1 px ring ), content 29, sidebar / tiles 34, widget 29 + 41 border r2,
	   tooltip 29 + 41 r2, label 210, idle value 127 */
	{ "primordial", IM_COL32( 29, 29, 29, 255 ), IM_COL32( 41, 41, 41, 255 ), IM_COL32( 34, 34, 34, 255 ), IM_COL32( 29, 29, 29, 255 ),
	  IM_COL32( 41, 41, 41, 255 ), IM_COL32( 41, 41, 41, 255 ), IM_COL32( 29, 29, 29, 255 ), IM_COL32( 210, 210, 210, 255 ),
	  IM_COL32( 127, 127, 127, 255 ), 9.f, 2.f, 2.f, e_font_names::font_name_primordial_roboto_13,
	  e_font_names::font_name_primordial_roboto_medium_13, false, true },
	/* aventum.dll ( Documents\!, payload GOVNO base 0x34500000 ) gui palette .data 0x34c3cab8..cb20, rounding 0 everywhere:
	   window 16 ( title on it ), group 19 + title + accent line on it ( band = child ), widget base 23 ( checkbox / slider
	   vertical grad 51 -> 23, button 23 / hover 51 ), outline 33 ( group ring is 22 ), combo list 19, idle label 149 =
	   text dim ( text 255 @ .5 on 19 = 137 ), active label = accent there ( widget body, not a row colour ). ring outside the
	   window = aventum_frame, so its inner border is off ( alpha 0 ). one font for every string, both slots */
	{ "aventum", IM_COL32( 16, 16, 16, 255 ), IM_COL32( 19, 19, 19, 255 ), IM_COL32( 19, 19, 19, 255 ), IM_COL32( 23, 23, 23, 255 ),
	  IM_COL32( 33, 33, 33, 255 ), IM_COL32( 0, 0, 0, 0 ), IM_COL32( 19, 19, 19, 255 ), IM_COL32( 255, 255, 255, 255 ),
	  IM_COL32( 149, 149, 149, 255 ), 0.f, 0.f, 0.f, e_font_names::font_name_aventum_verdana_14,
	  e_font_names::font_name_aventum_verdana_14, false, false, false, true },
};

/* aventum window render ( vfunc +0x23ebb0 -> +0x23da10 ): 4 one-px strips on the ring just outside the window, accent at the
   top-left + bottom-right corners fading to 22 ( top l->r, right b->t, left t->b, bottom r->l ), then ( 33, 33, 33 ) @
   alpha * .5 outline on the same ring */
static void aventum_frame( ImDrawList* list, const ImVec2& pos, const ImVec2& size )
{
	const ImVec2 min( pos.x - 1.f, pos.y - 1.f ), max( pos.x + size.x + 1.f, pos.y + size.y + 1.f );
	const ImU32 accent = ImGui::GetColorU32( ImGuiCol_::ImGuiCol_Accent ), dark = IM_COL32( 22, 22, 22, 255 );

	list->PushClipRect( min, max, false );
	list->AddRectFilledMultiColor( min, ImVec2( max.x, min.y + 1.f ), accent, dark, dark, accent );
	list->AddRectFilledMultiColor( ImVec2( max.x - 1.f, min.y ), max, dark, dark, accent, accent );
	list->AddRectFilledMultiColor( min, ImVec2( min.x + 1.f, max.y ), accent, accent, dark, dark );
	list->AddRectFilledMultiColor( ImVec2( min.x, max.y - 1.f ), max, dark, accent, accent, dark );
	list->AddRect( min, max, IM_COL32( 33, 33, 33, 127 ) );
	list->PopClipRect( );
}

/* aventum tab bar ( +0x240570 ): selected tab = 2 horizontal halves over its whole rect, accent alpha 0 -> 4 % -> 0 */
static void aventum_tab_glow( ImDrawList* list, const ImVec2& pos, const ImVec2& size, const ImColor& accent, const float amount )
{
	if ( amount > 0.f )
		RenderFadedGradientLine( list, pos, size, ImColor( accent.Value.x, accent.Value.y, accent.Value.z, 0.04f * amount ) );
}

/* primordial look, layout untouched: black 180 line 1 px outside the r9 frame, solid accent line under the band
   ( its header line, over the faded one ) */
static void primordial_frame( ImDrawList* list, const ImVec2& pos, const ImVec2& size, const float band_height )
{
	const ImVec2 max( pos.x + size.x, pos.y + size.y );
	list->PushClipRect( ImVec2( pos.x - 1.f, pos.y - 1.f ), ImVec2( max.x + 1.f, max.y + 1.f ), false );
	list->AddRect( ImVec2( pos.x - 1.f, pos.y - 1.f ), ImVec2( max.x + 1.f, max.y + 1.f ), IM_COL32( 0, 0, 0, 180 ),
	               ImGui::GetStyle( ).WindowRounding + 1.f );
	list->AddRectFilled( ImVec2( pos.x, pos.y + band_height - 1.f ), ImVec2( max.x, pos.y + band_height ),
	                     ImGui::GetColorU32( ImGuiCol_::ImGuiCol_Accent ) );
	list->PopClipRect( );
}

/* skeet look, layout untouched: 6 px frame outside the window ( 12 / 60 / 40 x3 / 60 ), 2 px bar over the band's top edge.
   bar = majorkahook g_color1..3 ( 37b1da -> cc46cd -> cce335 ), two halves; second row same rgb, half alpha */
static void gamesense_frame( ImDrawList* list, const ImVec2& pos, const ImVec2& size )
{
	static constexpr int k_layers[ 6 ] = { 12, 60, 40, 40, 40, 60 };

	const ImVec2 max( pos.x + size.x, pos.y + size.y );
	list->PushClipRect( ImVec2( pos.x - 6.f, pos.y - 6.f ), ImVec2( max.x + 6.f, max.y + 6.f ), false );

	for ( int i = 0; i < 6; i++ ) {
		const float o = 6.f - static_cast< float >( i );
		list->AddRect( ImVec2( pos.x - o, pos.y - o ), ImVec2( max.x + o, max.y + o ), IM_COL32( k_layers[ i ], k_layers[ i ], k_layers[ i ], 255 ) );
	}

	const float mid = ImFloor( pos.x + size.x / 2.f );
	for ( int row = 0; row < 2; row++ ) {
		const int a    = row ? 128 : 255;
		const float y  = pos.y + 1.f + static_cast< float >( row );
		const ImU32 c1 = IM_COL32( 55, 177, 218, a ), c2 = IM_COL32( 204, 70, 205, a ), c3 = IM_COL32( 204, 227, 53, a );
		list->AddRectFilledMultiColor( ImVec2( pos.x + 1.f, y ), ImVec2( mid, y + 1.f ), c1, c2, c2, c1 );
		list->AddRectFilledMultiColor( ImVec2( mid, y ), ImVec2( max.x - 1.f, y + 1.f ), c2, c3, c3, c2 );
	}

	list->PopClipRect( );
}

const int k_menu_style_count = static_cast< int >( IM_ARRAYSIZE( k_menu_styles ) );

static void menu_style_apply( ImGuiStyle& style, const menu_style_t& s )
{
	const auto set = [ & ]( const ImGuiCol slot, const ImU32 color ) { style.Colors[ slot ] = ImGui::ColorConvertU32ToFloat4( color ); };

	set( ImGuiCol_WindowBg, s.m_window );
	set( ImGuiCol_ChildBg, s.m_child );
	set( ImGuiCol_PopupBg, s.m_popup );
	set( ImGuiCol_Text, s.m_text );
	set( ImGuiCol_TextDisabled, s.m_text_dim );
	set( ImGuiCol_MenuBand, s.m_band );
	set( ImGuiCol_MenuFrame, s.m_frame );
	set( ImGuiCol_MenuOutline, s.m_outline );
	set( ImGuiCol_MenuWindowOutline, s.m_window_outline );

	style.WindowRounding = s.m_window_rounding;
	style.FrameRounding  = s.m_frame_rounding;
	style.PopupRounding  = s.m_popup_rounding;

	g_render.m_menu_font_slots[ 0 ] = s.m_font;
	g_render.m_menu_font_slots[ 1 ] = s.m_font_bold;

	g_menu_aventum = s.m_aventum;

	/* primordial scrollbar: track 34, thumb 41 / hover 61 ( held = accent, ScrollbarEx ), round ends */
	if ( s.m_primordial ) {
		set( ImGuiCol_ScrollbarBg, IM_COL32( 34, 34, 34, 255 ) );
		set( ImGuiCol_ScrollbarGrab, IM_COL32( 41, 41, 41, 255 ) );
		set( ImGuiCol_ScrollbarGrabHovered, IM_COL32( 61, 61, 61, 255 ) );
		style.ScrollbarRounding = 9.f;
	}

	/* clarity scrollbar: grab 31 idle + hover, track alpha 1 = themed path on, nothing visible */
	if ( s.m_clarity ) {
		set( ImGuiCol_ScrollbarBg, IM_COL32( 0, 0, 0, 1 ) );
		set( ImGuiCol_ScrollbarGrab, IM_COL32( 31, 31, 31, 255 ) );
		set( ImGuiCol_ScrollbarGrabHovered, IM_COL32( 31, 31, 31, 255 ) );
	}
}

const char* menu_build_date( )
{
	return build_date_text( ).c_str( );
}

void n_menu::impl_t::on_end_scene( )
{
	ImGui::GetStyle( ).Colors[ ImGuiCol_::ImGuiCol_Accent ] = GET_VARIABLE( g_variables.m_accent, c_color ).get_vec4( );

	image_pick_apply( );

	/* eject snaps shut: init thread releases the module at once, never under a menu frame */
	if ( g_ctx.m_eject_requested )
		this->m_anim_progress = 0.f;
	else {
		/* linear in real time; hitch cap keeps one long frame from skipping the fade */
		const float step = ImMin( ImGui::GetIO( ).DeltaTime, 1.f / 30.f ) / menu_anim_duration;

		this->m_anim_progress = ImClamp( this->m_anim_progress + ( this->m_opened ? step : -step ), 0.f, 1.f );
	}

	/* fallback: paint_traverse queues the blur under the cheat panels; no queue replay this frame -> draw it here */
	this->draw_background_blur( );

	if ( !this->m_opened && this->m_anim_progress <= 0.f )
		return;

	/* style is global: hud panels read rounding/colours, so restore it once the menu window is built */
	struct style_scope_t {
		ImGuiStyle m_saved = ImGui::GetStyle( );
		style_scope_t( )
		{
			menu_style_apply( ImGui::GetStyle( ),
			                  k_menu_styles[ ImClamp( GET_VARIABLE( g_variables.m_menu_style, int ), 0, k_menu_style_count - 1 ) ] );
			ImGui::PushFont( g_render.menu_font( false ) );
		}
		~style_scope_t( )
		{
			ImGui::PopFont( );
			ImGui::GetStyle( )              = this->m_saved;
			g_render.m_menu_font_slots[ 0 ] = e_font_names::font_name_verdana_11;
			g_render.m_menu_font_slots[ 1 ] = e_font_names::font_name_verdana_bd_11;
			g_menu_aventum                  = false;
		}
	} style_scope;

	constexpr auto background_height = menu_band_height;
	constexpr float bottom_band_height = menu_bottom_band_height;

	ImGuiWindowFlags window_flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoCollapse |
	                                ImGuiWindowFlags_::ImGuiWindowFlags_NoResize;

	if ( this->m_anim_progress < 0.999f )
		window_flags |= ImGuiWindowFlags_::ImGuiWindowFlags_NoInputs;

	ImGui::SetNextWindowSize( ImVec2( 750.f, 640.f - ( background_height - bottom_band_height ) ), ImGuiCond_::ImGuiCond_Always );

	ImGui::Begin( ( "botox-ui" ), 0, window_flags );
	{
		const auto window = ImGui::GetCurrentWindow( );

		const auto draw_list = window->DrawList;

		const auto size     = window->Size;
		const auto position = window->Pos;

		[ & ]( ) {
			ImGui::PushClipRect( ImVec2( position.x, position.y ), ImVec2( position.x + size.x, position.y + background_height ), false );
			draw_list->AddRectFilled( ImVec2( position.x, position.y ), ImVec2( position.x + size.x, position.y + background_height ),
			                          ImGui::GetColorU32( ImGuiCol_MenuBand ), ImGui::GetStyle( ).WindowRounding,
			                          ImDrawFlags_RoundCornersTop );
			ImGui::PopClipRect( );

			RenderFadedGradientLine( draw_list, ImVec2( position.x, position.y + background_height - 1.f ), ImVec2( size.x, 1.f ),
			                         ImGui::GetColorU32( ImGuiCol_::ImGuiCol_Accent ) );

			ImFont* const title_font = g_render.menu_font( true );
			ImFont* const date_font  = g_render.menu_font( false );

			const auto title_text      = ( "botox" );
			const std::string date_text = " | " + build_date_text( );
			const auto title_text_size = title_font->CalcTextSizeA( title_font->FontSize, FLT_MAX, 0.f, title_text );
			const auto date_text_size  = date_font->CalcTextSizeA( date_font->FontSize, FLT_MAX, 0.f, date_text.c_str( ) );

			const float title_x = position.x + ( ( size.x - title_text_size.x - date_text_size.x ) / 2.f );
			const float title_y = position.y + ( ( background_height - title_text_size.y ) / 2.f );

			const float date_y = title_y;

			draw_list->AddText( title_font, title_font->FontSize, ImVec2( title_x, title_y ), ImGui::GetColorU32( ImGuiCol_Text ), title_text );
			draw_list->AddText( date_font, date_font->FontSize, ImVec2( title_x + title_text_size.x, date_y ),
			                    ImGui::GetColorU32( ImGuiCol_::ImGuiCol_Accent ), date_text.c_str( ) );
		}( );

		ImGui::PushClipRect( ImVec2( position.x, position.y + size.y - bottom_band_height ), ImVec2( position.x + size.x, position.y + size.y ),
		                     false );
		draw_list->AddRectFilled( ImVec2( position.x, position.y + size.y - bottom_band_height ), ImVec2( position.x + size.x, position.y + size.y ),
		                          ImGui::GetColorU32( ImGuiCol_MenuBand ), ImGui::GetStyle( ).WindowRounding, ImDrawFlags_RoundCornersBottom );
		ImGui::PopClipRect( );

		/* border after both bands: bottom fill drawn over it hid the outline */
		ImGui::PushClipRect( ImVec2( position.x, position.y ), ImVec2( position.x + size.x, position.y + size.y ), false );
		draw_list->AddRect( ImVec2( position.x, position.y ), ImVec2( position.x + size.x, position.y + size.y ),
		                    ImGui::GetColorU32( ImGuiCol_MenuWindowOutline ), ImGui::GetStyle( ).WindowRounding );
		ImGui::PopClipRect( );

		RenderFadedGradientLine( draw_list, ImVec2( position.x, position.y + size.y - bottom_band_height ), ImVec2( size.x, 1.f ),
		                         ImGui::GetColorU32( ImGuiCol_::ImGuiCol_Accent ) );

		const menu_style_t& menu_style = k_menu_styles[ ImClamp( GET_VARIABLE( g_variables.m_menu_style, int ), 0, k_menu_style_count - 1 ) ];
		if ( menu_style.m_gamesense )
			gamesense_frame( draw_list, position, size );
		if ( menu_style.m_primordial )
			primordial_frame( draw_list, position, size, background_height );
		if ( menu_style.m_aventum )
			aventum_frame( draw_list, position, size );

		constexpr float tab_width   = 100.f;
		constexpr float tab_height  = 24.f;
		constexpr float tab_gap     = 6.f;
		constexpr float page_height = 17.f;

		/* page order = the case order of the tab_* switch; one page = no subtabs */
		struct menu_tab_t {
			const char* m_name;
			std::vector< const char* > m_pages;
		};

		static const menu_tab_t tabs[ ] = {
			{ "aimbot", { "main", "triggerbot" } }, { "visuals", { "esp", "world", "screen", "images" } }, { "movement", { "main", "indicators", "calculator", "recorder", "points" } },
			{ "misc", { "main", "player list", "cvars", "servers" } },   { "inventory", { "weapons", "player" } }, { "fonts", { "indicators", "esp", "chud hud", "default hud", "net graph" } },
			{ "settings", { "main", "lua" } },
		};

		constexpr int tab_count = static_cast< int >( IM_ARRAYSIZE( tabs ) );

		static int last_page[ tab_count ] = { };

		this->m_tab    = ImClamp( this->m_tab, 0, tab_count - 1 );
		this->m_subtab = ImClamp( this->m_subtab, 0, ImMax( static_cast< int >( tabs[ this->m_tab ].m_pages.size( ) ) - 1, 0 ) );

		const float tab_x = window->DC.CursorPos.x;
		float tab_y       = window->DC.CursorPos.y + background_height;

		ImFont* const tab_font  = g_render.menu_font( true );
		ImFont* const page_font = g_render.menu_font( false );
		const ImU32 accent      = ImGui::GetColorU32( ImGuiCol_::ImGuiCol_Accent );
		const ImColor accent_color( accent );
		const bool can_click    = ImGui::IsWindowHovered( );
		const float rounding    = ImGui::GetStyle( ).WindowRounding - 2.f;

		const auto tab_button = [ & ]( const char* name, const bool selected ) {
			const ImVec2 tab_min( tab_x, tab_y );
			const ImVec2 tab_max( tab_x + tab_width, tab_y + tab_height );

			const bool hovered = ImGui::IsMouseHoveringRect( tab_min, tab_max );

			const auto hashed_tab_name = ImHashStr( name );

			auto hovered_text_animation = ImAnimationHelper( hashed_tab_name + ImHashStr( "hovered-text-animation" ), ImGui::GetIO( ).DeltaTime );
			hovered_text_animation.Update( 2.f, hovered ? 2.f : -2.f, 0.5f );

			auto selected_animation = ImAnimationHelper( hashed_tab_name + ImHashStr( "selected-animation" ), ImGui::GetIO( ).DeltaTime );
			selected_animation.Update( 2.f, selected ? 2.f : -2.f );

			const float lit = selected_animation.AnimationData->second;

			draw_list->AddRectFilled( tab_min, tab_max, ImGui::GetColorU32( ImGuiCol_MenuBand ), rounding );
			if ( menu_style.m_aventum )
				aventum_tab_glow( draw_list, tab_min, ImVec2( tab_width, tab_height ), accent_color, lit );
			draw_list->AddRect( tab_min, tab_max, ImGui::GetColorU32( ImGuiCol_MenuOutline ), rounding );

			RenderFadedGradientLine( draw_list, ImVec2( tab_min.x, tab_max.y - 1.f ), ImVec2( tab_width, 1.f ),
			                         ImColor( accent_color.Value.x, accent_color.Value.y, accent_color.Value.z, lit ) );

			const auto text_size = tab_font->CalcTextSizeA( tab_font->FontSize, FLT_MAX, 0.f, name );

			/* aventum tab text: selected = accent, else 149, no hover */
			const ImU32 idle = menu_style.m_aventum ? ImGui::GetColorU32( ImGuiCol_TextDisabled )
			                                        : ImGui::GetColorU32( ImGuiCol_Text, hovered_text_animation.AnimationData->second );

			draw_list->AddText( tab_font, tab_font->FontSize,
			                    ImVec2( ImFloor( tab_min.x + ( tab_width - text_size.x ) / 2.f ), ImFloor( tab_min.y + ( tab_height - text_size.y ) / 2.f ) ),
			                    ImColor::Blend( idle, accent, lit ), name );

			tab_y = tab_max.y + tab_gap;

			return can_click && hovered && ImGui::IsMouseClicked( ImGuiMouseButton_Left );
		};

		[ & ]( ) {
			const ImVec2 box_min( tab_x, tab_y );
			const ImVec2 box_max( tab_x + tab_width, tab_y + tab_height );
			const bool hovered = ImGui::IsMouseHoveringRect( box_min, box_max );

			if ( ImGui::IsMouseClicked( ImGuiMouseButton_Left ) )
				this->m_search_focus = can_click && hovered;

			std::size_t length = std::strlen( this->m_search );
			if ( this->m_search_focus ) {
				for ( const ImWchar c : ImGui::GetIO( ).InputQueueCharacters ) {
					if ( c >= 32 && c < 127 && length < sizeof( this->m_search ) - 1 ) {
						this->m_search[ length++ ] = static_cast< char >( c );
						this->m_search[ length ]   = '\0';
					}
				}

				if ( ImGui::IsKeyPressed( ImGuiKey_Backspace ) && length > 0 ) {
					length                   = ImGui::GetIO( ).KeyCtrl ? 0 : length - 1;
					this->m_search[ length ] = '\0';
				}

				if ( ImGui::IsKeyPressed( ImGuiKey_Escape ) ) {
					length               = 0;
					this->m_search[ 0 ]  = '\0';
					this->m_search_focus = false;
				}

				if ( ImGui::IsKeyPressed( ImGuiKey_Enter ) )
					this->m_search_focus = false;
			}

			auto hovered_text_animation = ImAnimationHelper( ImHashStr( "menu search" ) + ImHashStr( "hovered-text-animation" ), ImGui::GetIO( ).DeltaTime );
			hovered_text_animation.Update( 2.f, hovered || this->m_search_focus ? 2.f : -2.f, 0.5f );

			draw_list->AddRectFilled( box_min, box_max, ImGui::GetColorU32( ImGuiCol_MenuBand ), rounding );
			draw_list->AddRect( box_min, box_max, ImGui::GetColorU32( ImGuiCol_MenuOutline ), rounding );

			const ImU32 text_color = ImGui::GetColorU32( ImGuiCol_Text, hovered_text_animation.AnimationData->second );

			if ( length > 0 || this->m_search_focus ) {
				const ImVec2 field_min( box_min.x + 3.f, box_min.y + 3.f ), field_max( box_max.x - 3.f, box_max.y - 3.f );
				draw_list->AddRectFilled( field_min, field_max, ImGui::GetColorU32( ImGuiCol_ChildBg ), ImGui::GetStyle( ).FrameRounding );
				draw_list->AddRect( field_min, field_max, ImGui::GetColorU32( ImGuiCol_MenuOutline ), ImGui::GetStyle( ).FrameRounding );
			}

			if ( length == 0 && !this->m_search_focus ) {
				const auto text_size = tab_font->CalcTextSizeA( tab_font->FontSize, FLT_MAX, 0.f, "search" );
				draw_list->AddText( tab_font, tab_font->FontSize,
				                    ImVec2( ImFloor( box_min.x + ( tab_width - text_size.x ) / 2.f ), ImFloor( box_min.y + ( tab_height - text_size.y ) / 2.f ) ),
				                    text_color, "search" );
			} else {
				const bool caret     = this->m_search_focus && static_cast< int >( ImGui::GetTime( ) * 2.0 ) % 2 == 0;
				const auto text_size = tab_font->CalcTextSizeA( tab_font->FontSize, FLT_MAX, 0.f, this->m_search );
				const float text_x   = ImFloor( ImMin( box_min.x + 6.f, box_max.x - 9.f - text_size.x ) );
				const float text_y   = ImFloor( box_min.y + ( tab_height - tab_font->FontSize ) / 2.f );

				draw_list->PushClipRect( ImVec2( box_min.x + 3.f, box_min.y ), ImVec2( box_max.x - 3.f, box_max.y ), true );
				draw_list->AddText( tab_font, tab_font->FontSize, ImVec2( text_x, text_y ), text_color, this->m_search );
				if ( caret )
					draw_list->AddLine( ImVec2( text_x + text_size.x + 1.f, text_y ), ImVec2( text_x + text_size.x + 1.f, text_y + tab_font->FontSize ),
					                    text_color );
				draw_list->PopClipRect( );
			}

			tab_y = box_max.y + tab_gap;
		}( );

		for ( int tab = 0; tab < tab_count; tab++ ) {
			const menu_tab_t& entry = tabs[ tab ];

			if ( tab_button( entry.m_name, tab == this->m_tab ) ) {
				this->m_tab       = tab;
				this->m_subtab    = last_page[ tab ];
				this->m_search[ 0 ] = '\0';
			}

			if ( entry.m_pages.empty( ) )
				continue;

			/* keybind default style: slot + alpha = open amount, tabs below slide */
			auto open_animation = ImAnimationHelper( ImHashStr( entry.m_name ) + ImHashStr( "pages-open-animation" ), ImGui::GetIO( ).DeltaTime );
			const float open    = open_animation.Update( 3.f, tab == this->m_tab ? 3.f : -3.f );
			if ( open <= 0.f )
				continue;

			const int page_count = static_cast< int >( entry.m_pages.size( ) );
			const float clip_top = tab_y - tab_gap;
			const float clip_bot = clip_top + page_count * ( page_height + 1.f ) * open;
			draw_list->PushClipRect( ImVec2( tab_x, clip_top ), ImVec2( tab_x + tab_width, clip_bot ), true );

			for ( int page = 0; page < page_count; page++ ) {
				const char* const page_name = entry.m_pages[ page ];

				const ImVec2 row_min( tab_x, tab_y - tab_gap + 1.f );
				const ImVec2 row_max( tab_x + tab_width, row_min.y + page_height );

				const bool hovered  = open >= 1.f && tab == this->m_tab && ImGui::IsMouseHoveringRect( row_min, row_max );
				const bool selected = page == ( tab == this->m_tab ? this->m_subtab : last_page[ tab ] );

				const auto hashed_page = ImHashStr( entry.m_name ) + ImHashStr( page_name );

				auto page_hover_animation = ImAnimationHelper( hashed_page + ImHashStr( "hovered-text-animation" ), ImGui::GetIO( ).DeltaTime );
				page_hover_animation.Update( 2.f, hovered ? 2.f : -2.f, 0.5f );

				auto page_selected_animation = ImAnimationHelper( hashed_page + ImHashStr( "selected-animation" ), ImGui::GetIO( ).DeltaTime );
				page_selected_animation.Update( 2.f, selected ? 2.f : -2.f );

				const auto page_text_size = page_font->CalcTextSizeA( page_font->FontSize, FLT_MAX, 0.f, page_name );

				/* aventum subtab bar ( 2nd glow copy, 0x34740e0d ): same 4 % glow, selected = accent, else 149 */
				if ( menu_style.m_aventum )
					aventum_tab_glow( draw_list, row_min, ImVec2( tab_width, page_height ), accent_color,
					                  page_selected_animation.AnimationData->second * open );

				ImColor page_color = ImColor::Blend( menu_style.m_aventum ? ImGui::GetColorU32( ImGuiCol_TextDisabled )
				                                                          : ImGui::GetColorU32( ImGuiCol_Text, page_hover_animation.AnimationData->second ),
				                                     accent, page_selected_animation.AnimationData->second );
				page_color.Value.w *= open;

				draw_list->AddText( page_font, page_font->FontSize,
				                    ImVec2( ImFloor( row_min.x + ( tab_width - page_text_size.x ) / 2.f ),
				                            ImFloor( row_min.y + ( page_height - page_text_size.y ) / 2.f ) ),
				                    page_color, page_name );

				if ( can_click && hovered && ImGui::IsMouseClicked( ImGuiMouseButton_Left ) ) {
					this->m_subtab      = page;
					last_page[ tab ]    = page;
					this->m_search[ 0 ] = '\0';
				}

				tab_y += ( page_height + 1.f ) * open;
			}

			draw_list->PopClipRect( );
		}

		/* eject sits on the sidebar floor, level with the bottom of the columns */
		tab_y = position.y + size.y - ImGui::GetStyle( ).WindowPadding.y - bottom_band_height - tab_height;

		/* init thread waits on m_eject_requested and does the release; never tear down here (d3d thread) */
		static bool open_eject_popup = false;
		if ( tab_button( "eject", false ) )
			open_eject_popup = true;

		if ( open_eject_popup ) {
			save_popup( "eject confirmation", open_eject_popup, ImVec2( 220.f, -1.f ), []( ) {
				if ( ImGui::Button( "yes", ImVec2( ( ImGui::GetRowFrameWidth( ) - 14.f ) * 0.5f, 15.f ) ) ) {
					open_eject_popup = false;

					// close menu first: release must not run under an open frame
					g_menu.m_opened         = false;
					g_ctx.m_eject_requested = true;
				}

				ImGui::SameLine( );

				if ( ImGui::Button( "no", ImVec2( -1.f, 15.f ) ) )
					open_eject_popup = false;
			} );
		}

		const float content_indent = tab_width + ImGui::GetStyle( ).ItemSpacing.x;
		ImGui::Indent( content_indent );

		ImGui::SetCursorPosY( ImGui::GetCursorPosY( ) + 25.f );

		if ( this->m_search[ 0 ] )
			this->search_page( );
		else {
			/* own id per page: each page keeps its own column scroll + group heights */
			ImGui::PushID( this->m_tab * 16 + this->m_subtab );
			this->draw_tab( );
			ImGui::PopID( );
		}

		ImGui::Unindent( content_indent );
	}
	const ImVec2 menu_pos  = ImGui::GetWindowPos( );
	const ImVec2 menu_size = ImGui::GetWindowSize( );
	ImGui::End( );

	float side_x = menu_pos.x + menu_size.x + 10.f;

	/* own window right of the menu while visuals > esp is open, menu band look */
	if ( this->m_tab == 1 && this->m_subtab == 0 && !this->m_search[ 0 ] && GET_VARIABLE( g_variables.m_players_preview, bool ) ) {
		const float padding = ImGui::GetStyle( ).WindowPadding.x;
		const ImVec2 size( n_esp_preview::k_width + padding * 2.f, menu_band_height + n_esp_preview::k_height + padding * 2.f );

		ImGui::SetNextWindowPos( ImVec2( side_x, menu_pos.y ), ImGuiCond_Always );
		ImGui::SetNextWindowSize( size, ImGuiCond_Always );

		if ( ImGui::Begin( "botox-esp-preview", nullptr,
		                   ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
		                       ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
		                       ( this->m_anim_progress < 0.999f ? ImGuiWindowFlags_NoInputs : 0 ) ) ) {
			ImDrawList* const draw_list = ImGui::GetWindowDrawList( );
			const ImVec2 position       = ImGui::GetWindowPos( );

			/* window clip is inset by the padding: open it to the edges like the menu band */
			ImGui::PushClipRect( position, ImVec2( position.x + size.x, position.y + menu_band_height ), false );
			draw_list->AddRectFilled( position, ImVec2( position.x + size.x, position.y + menu_band_height ), ImGui::GetColorU32( ImGuiCol_MenuBand ),
			                          ImGui::GetStyle( ).WindowRounding, ImDrawFlags_RoundCornersTop );
			RenderFadedGradientLine( draw_list, ImVec2( position.x, position.y + menu_band_height - 1.f ), ImVec2( size.x, 1.f ),
			                         ImGui::GetColorU32( ImGuiCol_::ImGuiCol_Accent ) );
			ImGui::PopClipRect( );

			ImFont* const title_font = g_render.menu_font( true );
			const char* const title  = "esp preview";
			const ImVec2 title_size  = title_font->CalcTextSizeA( title_font->FontSize, FLT_MAX, 0.f, title );
			draw_list->AddText( title_font, title_font->FontSize,
			                    ImVec2( position.x + ( size.x - title_size.x ) * 0.5f, position.y + ( menu_band_height - title_size.y ) * 0.5f ),
			                    ImGui::GetColorU32( ImGuiCol_Text ), title );

			ImGui::SetCursorPos( ImVec2( padding, menu_band_height + padding ) );
			g_esp_preview.draw_body( );

			// window outline like the menu's, last so nothing covers it
			ImGui::PushClipRect( position, ImVec2( position.x + size.x, position.y + size.y ), false );
			draw_list->AddRect( position, ImVec2( position.x + size.x, position.y + size.y ), ImGui::GetColorU32( ImGuiCol_MenuWindowOutline ),
			                    ImGui::GetStyle( ).WindowRounding );
			ImGui::PopClipRect( );
		}
		ImGui::End( );

		side_x += size.x + 10.f;
	}

	/* own window, still in the style scope: menu colours + font, fades with the menu (fade_draw_lists) */
	const MsSettings minesweeper = { &GET_VARIABLE( g_variables.m_minesweeper, bool ),       &GET_VARIABLE( g_variables.m_minesweeper_night, bool ),
	                                 &GET_VARIABLE( g_variables.m_minesweeper_difficulty, int ), &GET_VARIABLE( g_variables.m_minesweeper_width, int ),
	                                 &GET_VARIABLE( g_variables.m_minesweeper_height, int ),   &GET_VARIABLE( g_variables.m_minesweeper_mines, int ) };
	Minesweeper_Draw( minesweeper, g_render.menu_font( true ), g_render.m_fonts[ e_font_names::font_name_minesweeper_19 ], this->m_anim_progress >= 0.999f,
	                  ImVec2( side_x, menu_pos.y ) );
}

void n_menu::impl_t::draw_tab( )
{
	switch ( this->m_tab ) {
	case 0: this->tab_aimbot( ); break;
	case 1: this->tab_visuals( ); break;
	case 2: this->tab_movement( ); break;
	case 3: this->tab_misc( ); break;
	case 4: this->tab_inventory( ); break;
	case 5: this->tab_fonts( ); break;
	case 6: this->tab_settings( ); break;
	}
}

/* every searchable page drawn through the imgui row filter. a tab with no hits last frame runs in a 1x1 probe ( never
   clipped, so it still counts ); a tab with hits gets a group. a scrolled-out group skips its items: keep its old state */
void n_menu::impl_t::search_page( )
{
	struct search_tab_t {
		const char* m_name;
		int m_tab;
		std::vector< int > m_pages;
	};

	/* skipped: calculator, recorder, points, player list, cvars, servers, lua = lists + previews, not rows */
	static const search_tab_t tabs[ ] = {
		{ "aimbot", 0, { 0, 1 } },     { "visuals", 1, { 0, 1, 2 } }, { "movement", 2, { 0, 1 } },        { "misc", 3, { 0 } },
		{ "inventory", 4, { 0, 1 } }, { "fonts", 5, { 0, 1, 2, 3, 4 } }, { "settings", 6, { 0 } },
	};

	constexpr int tab_count = static_cast< int >( IM_ARRAYSIZE( tabs ) );
	static bool hits[ tab_count ] = { };

	const int saved_tab    = this->m_tab;
	const int saved_subtab = this->m_subtab;

	const auto run = [ & ]( const search_tab_t& entry ) {
		ImGui::SetSearchFilter( this->m_search );
		s_menu_flat = true;

		for ( const int page : entry.m_pages ) {
			this->m_tab    = entry.m_tab;
			this->m_subtab = page;
			ImGui::PushID( page );
			this->draw_tab( );
			ImGui::PopID( );
		}

		s_menu_flat = false;
		const bool found = ImGui::GetSearchHits( ) > 0;
		ImGui::SetSearchFilter( nullptr );
		return found;
	};

	bool shown[ tab_count ] = { };
	std::copy( std::begin( hits ), std::end( hits ), std::begin( shown ) );

	ImGui::PushID( "search" );

	const ImVec2 cursor = ImGui::GetCursorPos( );
	ImGui::BeginChild( "##search probe", ImVec2( 1.f, 1.f ), false,
	                   ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoInputs, false );
	/* zero-area clip: probe counts rows, draws nothing */
	const ImVec2 probe_pos = ImGui::GetWindowPos( );
	ImGui::PushClipRect( probe_pos, probe_pos, true );
	for ( int i = 0; i < tab_count; i++ ) {
		if ( !shown[ i ] )
			hits[ i ] = run( tabs[ i ] );
	}
	ImGui::PopClipRect( );
	ImGui::EndChild( );
	ImGui::SetCursorPos( cursor );

	menu_columns_begin( );

	if ( std::none_of( std::begin( hits ), std::end( hits ), []( const bool hit ) { return hit; } ) )
		ImGui::TextDisabled( "nothing found" );

	for ( int column = 0; column < 2; column++ ) {
		if ( column == 1 )
			menu_columns_next( );

		for ( int i = 0, slot = 0; i < tab_count; i++ ) {
			if ( !shown[ i ] || slot++ % 2 != column )
				continue;

			if ( menu_group_begin( tabs[ i ].m_name ) )
				hits[ i ] = run( tabs[ i ] );
			menu_group_end( );
		}
	}

	menu_columns_end( );

	ImGui::PopID( );

	this->m_tab    = saved_tab;
	this->m_subtab = saved_subtab;
}

static void triggerbot_page( )
{
	auto& selected = GET_VARIABLE( g_variables.m_triggerbot_weapon_settings, int );
	selected       = ImClamp( selected, 0, aim_config_max - 1 );

	const auto check = [ &selected ]( const char* label, const std::uint32_t variable ) {
		auto& values = GET_VARIABLE( variable, std::vector< bool > );
		bool value   = values[ selected ];
		if ( ImGui::Checkbox( label, &value ) )
			values[ selected ] = value;
		return value;
	};

	const auto slider = [ &selected ]( const char* label, const std::uint32_t variable, const int min, const int max, const char* format ) {
		ImGui::SliderInt( label, &GET_VARIABLE( variable, std::vector< int > )[ selected ], min, max, format );
	};

	menu_columns_begin( );

	if ( menu_group_begin( "master" ) ) {
		ImGui::Checkbox( "enable triggerbot", &GET_VARIABLE( g_variables.m_triggerbot, bool ) );
		ImGui::Keybind( "trigger key", &GET_VARIABLE( g_variables.m_triggerbot_key, key_bind_t ) );

		ImGui::Combo( "weapon##triggerbot", &selected, "general\0pistols\0heavy pistols\0rifles\0smg\0sniper\0scout\0heavy\0" );
		if ( selected != aim_config_general )
			check( "override general##triggerbot", g_variables.m_triggerbot_override );
	}
	menu_group_end( );

	if ( menu_group_begin( "filters" ) ) {
		if ( check( "filter flashes", g_variables.m_triggerbot_filter_flash ) ) {
			ImGui::OptionPopup(
				"filter flashes settings", [ & ]( ) { slider( "min flash amount", g_variables.m_triggerbot_filter_flash_min, 1, 100, "%d%%" ); },
				ImVec2( 220.f, -1.f ) );
		}
		check( "filter smokes", g_variables.m_triggerbot_filter_smoke );
		check( "filter teammates", g_variables.m_triggerbot_filter_teammates );
		check( "filter self in air", g_variables.m_triggerbot_filter_self_air );
		check( "filter enemy in air", g_variables.m_triggerbot_filter_enemy_air );
	}
	menu_group_end( );

	menu_columns_next( );

	if ( menu_group_begin( "targets" ) ) {
		const std::vector< const char* > hitbox_labels = { "head", "chest", "stomach", "arms", "legs" };
		auto& all                                      = GET_VARIABLE( g_variables.m_triggerbot_hitboxes, std::vector< bool > );
		std::vector< bool > hitboxes( all.begin( ) + selected * 5, all.begin( ) + selected * 5 + 5 );
		ImGui::MultiCombo( "hitboxes##triggerbot", hitboxes, hitbox_labels, 5 );
		std::copy( hitboxes.begin( ), hitboxes.end( ), all.begin( ) + selected * 5 );
		slider( "minimum damage", g_variables.m_triggerbot_min_damage, 0, 100, "%d hp" );
		slider( "shot delay", g_variables.m_triggerbot_shot_delay, 0, 500, "%d ms" );
		check( "through walls", g_variables.m_triggerbot_through_walls );
		if ( check( "backtrack##triggerbot", g_variables.m_triggerbot_backtrack ) ) {
			ImGui::OptionPopup(
				"triggerbot backtrack settings", [ & ]( ) { slider( "backtrack time##triggerbot", g_variables.m_triggerbot_backtrack_time, 0, 200, "%d ms" ); },
				ImVec2( 220.f, -1.f ) );
		}
		if ( check( "use hitchance", g_variables.m_triggerbot_hitchance ) ) {
			ImGui::OptionPopup(
				"use hitchance settings", [ & ]( ) { slider( "hit chance", g_variables.m_triggerbot_hitchance_amount, 0, 100, "%d%%" ); },
				ImVec2( 220.f, -1.f ) );
		}
	}
	menu_group_end( );

	menu_columns_end( );
}

void n_menu::impl_t::tab_aimbot( )
{
	if ( this->m_subtab == 1 ) {
		triggerbot_page( );
		return;
	}

	struct weapon_config_t {
		const char* m_name;
		std::uint32_t m_override, m_fov, m_smooth, m_rcs, m_hitboxes, m_lethal;
	};

	static const weapon_config_t weapon_configs[ aim_config_max ] = {
		{ "general", 0, g_variables.m_aimbot_general_fov, g_variables.m_aimbot_general_smooth, g_variables.m_aimbot_general_rcs,
		  g_variables.m_aimbot_hitboxes, g_variables.m_aimbot_lethal_body },
		{ "pistol", g_variables.m_aimbot_pistol_override, g_variables.m_aimbot_pistol_fov, g_variables.m_aimbot_pistol_smooth,
		  g_variables.m_aimbot_pistol_rcs, g_variables.m_aimbot_pistol_hitboxes, g_variables.m_aimbot_pistol_lethal_body },
		{ "heavy pistol", g_variables.m_aimbot_heavy_pistol_override, g_variables.m_aimbot_heavy_pistol_fov,
		  g_variables.m_aimbot_heavy_pistol_smooth, g_variables.m_aimbot_heavy_pistol_rcs, g_variables.m_aimbot_heavy_pistol_hitboxes,
		  g_variables.m_aimbot_heavy_pistol_lethal_body },
		{ "rifle", g_variables.m_aimbot_rifle_override, g_variables.m_aimbot_rifle_fov, g_variables.m_aimbot_rifle_smooth,
		  g_variables.m_aimbot_rifle_rcs, g_variables.m_aimbot_rifle_hitboxes, g_variables.m_aimbot_rifle_lethal_body },
		{ "smg", g_variables.m_aimbot_smg_override, g_variables.m_aimbot_smg_fov, g_variables.m_aimbot_smg_smooth, g_variables.m_aimbot_smg_rcs,
		  g_variables.m_aimbot_smg_hitboxes, g_variables.m_aimbot_smg_lethal_body },
		{ "sniper", g_variables.m_aimbot_sniper_override, g_variables.m_aimbot_sniper_fov, g_variables.m_aimbot_sniper_smooth,
		  g_variables.m_aimbot_sniper_rcs, g_variables.m_aimbot_sniper_hitboxes, g_variables.m_aimbot_sniper_lethal_body },
		{ "scout", g_variables.m_aimbot_scout_override, g_variables.m_aimbot_scout_fov, g_variables.m_aimbot_scout_smooth,
		  g_variables.m_aimbot_scout_rcs, g_variables.m_aimbot_scout_hitboxes, g_variables.m_aimbot_scout_lethal_body },
		{ "heavy", g_variables.m_aimbot_heavy_override, g_variables.m_aimbot_heavy_fov, g_variables.m_aimbot_heavy_smooth,
		  g_variables.m_aimbot_heavy_rcs, g_variables.m_aimbot_heavy_hitboxes, g_variables.m_aimbot_heavy_lethal_body },
	};

	menu_columns_begin( );

	if ( menu_group_begin( "main" ) ) {
		ImGui::Checkbox( "aimbot master switch", &GET_VARIABLE( g_variables.m_aimbot_enable, bool ) );

		ImGui::Checkbox( "aim on key", &GET_VARIABLE( g_variables.m_aimbot_on_key, bool ) );
		ImGui::Keybind( "aim key", &GET_VARIABLE( g_variables.m_aimbot_key, key_bind_t ) );

		ImGui::Checkbox( "silent aim", &GET_VARIABLE( g_variables.m_aimbot_silent, bool ) );
		ImGui::SliderFloat( "silent aim step", &GET_VARIABLE( g_variables.m_aimbot_silent_step, float ), 0.f, 90.f, "%.0f deg" );

		ImGui::Checkbox( "camlock", &GET_VARIABLE( g_variables.m_aimbot_camlock, bool ) );
		ImGui::Checkbox( "no target switching", &GET_VARIABLE( g_variables.m_aimbot_no_switch, bool ) );
		ImGui::SliderFloat( "switch delay after kill", &GET_VARIABLE( g_variables.m_aimbot_switch_delay, float ), 0.f, 1.f, "%.2f s",
		                    ImGuiSliderFlags_AlwaysClamp );

		ImGui::Checkbox( "target team", &GET_VARIABLE( g_variables.m_aimbot_target_team, bool ) );
		ImGui::Checkbox( "scale fov with scope", &GET_VARIABLE( g_variables.m_aimbot_scope_fov_scale, bool ) );

		auto& selected = GET_VARIABLE( g_variables.m_aimbot_weapon_settings, int );
		ImGui::Combo( "weapon settings", &selected, "general\0pistols\0heavy pistols\0rifles\0smg\0sniper\0scout\0heavy\0" );

		if ( selected >= 0 && selected < aim_config_max ) {
			const weapon_config_t& config = weapon_configs[ selected ];

			if ( selected != aim_config_general )
				ImGui::Checkbox( std::format( "override general##{}", config.m_name ).c_str( ), &GET_VARIABLE( config.m_override, bool ) );

			ImGui::SliderFloat( std::format( "{} fov", config.m_name ).c_str( ), &GET_VARIABLE( config.m_fov, float ), 0.f, 180.f, "%.0f" );
			/* silent ignores smooth ( aimbot.cpp ), camlock turns silent off */
			if ( !GET_VARIABLE( g_variables.m_aimbot_silent, bool ) || GET_VARIABLE( g_variables.m_aimbot_camlock, bool ) )
				ImGui::SliderFloat( std::format( "{} smoothness", config.m_name ).c_str( ), &GET_VARIABLE( config.m_smooth, float ), 1.f, 30.f, "%.0f" );
			ImGui::SliderFloat( std::format( "{} rcs", config.m_name ).c_str( ), &GET_VARIABLE( config.m_rcs, float ), 0.f, 100.f, "%.0f" );

			const std::vector< const char* > hitbox_labels = { "head", "neck", "chest", "stomach", "pelvis", "arms", "legs" };
			auto& hitboxes                                 = GET_VARIABLE( config.m_hitboxes, std::vector< bool > );
			ImGui::MultiCombo( std::format( "hitboxes##{}", config.m_name ).c_str( ), hitboxes, hitbox_labels, hitboxes.size( ) );
			ImGui::Checkbox( std::format( "bodyshot if lethal##{}", config.m_name ).c_str( ), &GET_VARIABLE( config.m_lethal, bool ) );
		}
	}
	menu_group_end( );

	menu_columns_next( );

	if ( menu_group_begin( "configuration" ) ) {
		ImGui::SliderInt( "rcs start bullet", &GET_VARIABLE( g_variables.m_aimbot_rcs_start, int ), 1, 10 );
		ImGui::SliderFloat( "rcs pitch", &GET_VARIABLE( g_variables.m_aimbot_rcs_pitch, float ), 0.f, 100.f, "%.0f%%" );
		ImGui::SliderFloat( "rcs yaw", &GET_VARIABLE( g_variables.m_aimbot_rcs_yaw, float ), 0.f, 100.f, "%.0f%%" );
		ImGui::Checkbox( "rcs only with aimbot", &GET_VARIABLE( g_variables.m_aimbot_rcs_only_with_aimbot, bool ) );

		ImGui::Checkbox( "autowall", &GET_VARIABLE( g_variables.m_aimbot_autowall, bool ) );
		if ( GET_VARIABLE( g_variables.m_aimbot_autowall, bool ) ) {
			ImGui::OptionPopup(
				"autowall settings", [ & ]( ) { ImGui::SliderInt( "min damage", &GET_VARIABLE( g_variables.m_aimbot_min_damage, int ), 1, 100 ); },
				ImVec2( 220.f, -1.f ) );
		}

		ImGui::Checkbox( "backtrack", &GET_VARIABLE( g_variables.m_backtrack_enable, bool ) );
		if ( GET_VARIABLE( g_variables.m_backtrack_enable, bool ) ) {
			ImGui::OptionPopup(
				"backtrack settings",
				[ & ]( ) {
					ImGui::Checkbox( "aim at backtrack", &GET_VARIABLE( g_variables.m_aimbot_aim_at_backtrack, bool ) );
					ImGui::SliderInt( "backtrack time", &GET_VARIABLE( g_variables.m_backtrack_time_limit, int ), 0, 200, "%d ms",
				                      ImGuiSliderFlags_AlwaysClamp );
					ImGui::Checkbox( "extended", &GET_VARIABLE( g_variables.m_backtrack_extend, bool ) );
					if ( GET_VARIABLE( g_variables.m_backtrack_extend, bool ) ) {
						ImGui::SliderInt( "extend amount", &GET_VARIABLE( g_variables.m_backtrack_extend_amount, int ), 0, 200, "%d ms",
					                      ImGuiSliderFlags_AlwaysClamp );
					}
				},
				ImVec2( 220.f, -1.f ) );
		}

		/* weapon_accuracy_nospread, held only across its shot (render never sees it). hosted
		   servers only; sm_nospread = remote path, needs the sourcemod plugin */
		ImGui::Checkbox( "nospread", &GET_VARIABLE( g_variables.m_nospread_enable, bool ) );
		if ( GET_VARIABLE( g_variables.m_nospread_enable, bool ) ) {
			ImGui::OptionPopup(
				"nospread settings", [ & ]( ) { ImGui::Checkbox( "sm_nospread", &GET_VARIABLE( g_variables.m_nospread_sourcemod, bool ) ); },
				ImVec2( 220.f, -1.f ) );
		}

		ImGui::Checkbox( "zeus bug", &GET_VARIABLE( g_variables.m_zeusbug, bool ) );
		ImGui::Keybind( "zeus bug key", &GET_VARIABLE( g_variables.m_zeusbug_key, key_bind_t ) );
		ImGui::Checkbox( "zeus bug swap back", &GET_VARIABLE( g_variables.m_zeusbug_swapback, bool ) );

		ImGui::Checkbox( "backstab assist", &GET_VARIABLE( g_variables.m_backstab, bool ) );
		ImGui::Keybind( "backstab assist key", &GET_VARIABLE( g_variables.m_backstab_key, key_bind_t ) );
	}
	menu_group_end( );

	if ( menu_group_begin( "grenade aimbot" ) ) {
		ImGui::Checkbox( "grenade aimbot", &GET_VARIABLE( g_variables.m_grenade_aim, bool ) );
		ImGui::Keybind( "grenade aim key", &GET_VARIABLE( g_variables.m_grenade_aim_key, key_bind_t ) );

		const std::vector< const char* > grenade_labels = { "flashbang", "he grenade", "smoke", "molotov", "decoy", "tactical awareness" };
		auto& grenade_types                             = GET_VARIABLE( g_variables.m_grenade_aim_types, std::vector< bool > );
		ImGui::MultiCombo( "grenades##grenade aim", grenade_types, grenade_labels, grenade_types.size( ) );
		ImGui::SliderFloat( "grenade fov", &GET_VARIABLE( g_variables.m_grenade_aim_fov, float ), 1.f, 180.f, "%.0f" );
		ImGui::Combo( "arc##grenade aim", &GET_VARIABLE( g_variables.m_grenade_aim_arc, int ), "auto\0low\0lob\0" );
		ImGui::Checkbox( "wall bounce##grenade aim", &GET_VARIABLE( g_variables.m_grenade_aim_bounce, bool ) );
		ImGui::Checkbox( "silent##grenade aim", &GET_VARIABLE( g_variables.m_grenade_aim_silent, bool ) );
		ImGui::Checkbox( "auto throw##grenade aim", &GET_VARIABLE( g_variables.m_grenade_aim_auto_throw, bool ) );
		ImGui::Checkbox( "draw path##grenade aim", &GET_VARIABLE( g_variables.m_grenade_aim_draw, bool ) );
		if ( GET_VARIABLE( g_variables.m_grenade_aim_draw, bool ) )
			ImGui::OptionPopup(
				"grenade aim path settings",
				[ & ]( ) {
					ImGui::ColorEdit4( "path##grenade aim color", &GET_VARIABLE( g_variables.m_grenade_aim_color, c_color ),
				                       color_picker_alpha_flags );
				},
				ImVec2( 220.f, -1.f ) );
	}
	menu_group_end( );

	menu_columns_end( );
}
