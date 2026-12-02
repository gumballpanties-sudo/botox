#pragma once
/* world anchored tag in botox panel chrome ( recorder clipper box / route calc look ): dark body, grey border,
   bold title band + faded accent line, rows = grey label left / value right. includer has render + imgui. */
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

namespace n_world_panel
{
	enum e_tone { tone_white, tone_accent, tone_grey };

	struct row_t {
		std::string label, value;
		int tone = tone_white;
	};

	/* above: panel bottom gap px over anchor, else top gap px under. runs on render thread, owns its data */
	inline void enqueue( const c_vector_2d& anchor, std::string title, std::vector< row_t > rows = { }, const float alpha = 1.f, const bool above = true,
	                     const float gap = 8.f )
	{
		if ( alpha <= 0.f )
			return;

		callback_draw_object_t obj{ };
		obj.m_callback = [ x = anchor.m_x, y = anchor.m_y, title = std::move( title ), rows = std::move( rows ), alpha, above, gap ]( ImDrawList* list ) {
			ImFont* font = g_render.m_fonts[ e_font_names::font_name_verdana_11 ];
			ImFont* bold = g_render.m_fonts[ e_font_names::font_name_verdana_bd_11 ];
			if ( !font || !bold )
				return;

			constexpr float band = 25.f, pad = 8.f;
			const auto tw        = []( ImFont* f, const std::string& s ) { return f->CalcTextSizeA( f->FontSize, FLT_MAX, 0.f, s.c_str( ) ).x; };
			const float row_h    = font->FontSize + 2.f;

			float width = tw( bold, title ) + 40.f;
			for ( const auto& r : rows )
				width = ( std::max )( width, tw( font, r.label ) + 22.f + tw( font, r.value ) + pad * 2.f );
			const float height = rows.empty( ) ? band : band + pad + row_h * static_cast< float >( rows.size( ) );

			const float x0 = std::floor( x - width * 0.5f );
			const float y0 = std::floor( above ? y - gap - height : y + gap );
			const ImVec2 p0( x0, y0 ), p1( x0 + width, y0 + height );

			const float rounding = ImGui::GetStyle( ).WindowRounding;
			ImVec4 bg            = ImGui::GetStyleColorVec4( ImGuiCol_::ImGuiCol_WindowBg );
			bg.w                 = alpha;
			ImVec4 accent        = ImGui::GetStyleColorVec4( ImGuiCol_::ImGuiCol_Accent );
			accent.w             = alpha;

			list->AddRectFilled( p0, p1, ImGui::GetColorU32( bg ), rounding );
			list->AddRectFilled( p0, ImVec2( p1.x, y0 + band ), ImColor( 25 / 255.f, 25 / 255.f, 25 / 255.f, alpha ), rounding,
			                     rows.empty( ) ? ImDrawFlags_RoundCornersAll : ImDrawFlags_RoundCornersTop );
			RenderFadedGradientLine( list, ImVec2( x0, y0 + band - 1.f ), ImVec2( width, 1.f ), ImColor( accent ) );

			const ImVec2 ts = bold->CalcTextSizeA( bold->FontSize, FLT_MAX, 0.f, title.c_str( ) );
			list->AddText( bold, bold->FontSize, ImVec2( std::floor( x0 + ( width - ts.x ) * 0.5f ), std::floor( y0 + ( band - ts.y ) * 0.5f ) ),
			               ImColor( 1.f, 1.f, 1.f, alpha ), title.c_str( ) );

			float row_y = y0 + band + 2.f;
			for ( const auto& r : rows ) {
				const ImU32 value_col = r.tone == tone_accent ? ImGui::GetColorU32( accent )
				                        : r.tone == tone_grey ? static_cast< ImU32 >( ImColor( 0.5f, 0.5f, 0.5f, alpha ) )
				                                              : static_cast< ImU32 >( ImColor( 1.f, 1.f, 1.f, alpha ) );
				list->AddText( font, font->FontSize, ImVec2( x0 + pad, row_y ), ImColor( 0.63f, 0.63f, 0.63f, alpha ), r.label.c_str( ) );
				list->AddText( font, font->FontSize, ImVec2( x0 + width - pad - tw( font, r.value ), row_y ), value_col, r.value.c_str( ) );
				row_y += row_h;
			}

			list->AddRect( ImVec2( x0 + 1.f, y0 + 1.f ), ImVec2( p1.x - 1.f, p1.y - 1.f ), ImColor( 50 / 255.f, 50 / 255.f, 50 / 255.f, alpha ), rounding );
		};
		g_render.m_draw_data.emplace_back( e_draw_type::draw_type_callback, std::make_any< callback_draw_object_t >( std::move( obj ) ) );
	}

	/* panel palette ring: dark fill, grey border, inner colour line */
	inline void enqueue_dot( const c_vector_2d& c, const float r, const unsigned int ring, const float alpha = 1.f )
	{
		callback_draw_object_t obj{ };
		obj.m_callback = [ c, r, ring, alpha ]( ImDrawList* list ) {
			ImVec4 bg = ImGui::GetStyleColorVec4( ImGuiCol_::ImGuiCol_WindowBg );
			bg.w      = alpha;
			const ImVec2 o( c.m_x, c.m_y );
			list->AddCircleFilled( o, r, ImGui::GetColorU32( bg ), 32 );
			list->AddCircle( o, r, ImColor( 50 / 255.f, 50 / 255.f, 50 / 255.f, alpha ), 32, 3.f );
			list->AddCircle( o, r - 0.5f, ring, 32, 1.f );
		};
		g_render.m_draw_data.emplace_back( e_draw_type::draw_type_callback, std::make_any< callback_draw_object_t >( std::move( obj ) ) );
	}
}
