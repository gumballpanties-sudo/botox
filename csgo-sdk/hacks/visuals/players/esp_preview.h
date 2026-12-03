#pragma once
#include <atomic>
#include <cstdint>
#include <mutex>
#include <vector>

#include "../../../globals/render/render.h"

class c_texture;
struct studiohdr_t;
struct matrix3x4_t;
struct IDirect3DTexture9;

/* visuals > esp "esp preview" box right of the menu: a CMergedMDL agent ( the game's own inventory / main menu model renderer, no
   entity, works in the main menu ) drawn into an own render target with the live chams passes, the 2d esp from n_players::draw_player
   on top. backtrack = 64 fake records shifted right ( a strafing target ), thinned by the live ghost cap */
namespace n_esp_preview
{
	/* csgo legacy client.dll CMergedMDL ( tier3/mdlutils.h ), checked by disasm of the ctor + vtable: root CMDL +4, m_MDLToWorld +0x6A0,
	   merge CUtlVector< MDLData_t > +0x6D4 ( element 0x6D0, size +0xC ), pose params +0x6E8, layers +0x748, size 0x75C. vtable 0 = Draw( matrix ),
	   3 = scalar deleting dtor, 4 = SetMDL( name ) ( 5 = handle, reversed ). CMDL: handle +0x3C, Color +0x46, sequence +0x54, time +0x60,
	   use seq fps +0x675, time basis +0x67C. shared with lua model:animate */
	namespace mdl
	{
		constexpr int k_model_size = 0x75C;
		constexpr int k_root = 0x4, k_root_to_world = 0x6A0, k_merge = 0x6D4, k_mdl_data = 0x6D0, k_pose = 0x6E8, k_layers = 0x748;
		constexpr int k_handle = 0x3C, k_color = 0x46, k_sequence = 0x54, k_time = 0x60, k_use_fps = 0x675, k_time_basis = 0x67C;

		using ctor_t         = void( __thiscall* )( void* );
		using set_up_bones_t = void( __thiscall* )( void*, const matrix3x4_t*, int, matrix3x4_t*, const float*, void*, int );

		/* client.dll sig scans, done on the first call ( game thread ). null = signature missing */
		ctor_t find_ctor( );
		set_up_bones_t find_set_up_bones( );
	}

	constexpr float k_width  = 260.f;
	constexpr float k_height = 400.f;

	/* render thread: the d3d texture behind a material system render target, null while it has none */
	IDirect3DTexture9* raw_texture( c_texture* texture );

	struct impl_t {
		/* game thread, MatSystemTopPanel paint: model + chams into the target, esp into the draw list */
		void on_paint_traverse( );
		void on_eject( );

		/* game thread: old csgo is about to flush a model it merged. drop it now ( its CMDLs cache hdr / bone merge state ),
		   rebuild from stage 5 on the next paints, last image stays up meanwhile */
		void rebuild( );

		/* render thread, inside the preview window: image + esp, drag rotates, drag the split line = wall preview */
		void draw_body( );

	private:
		bool init( );
		void render( );

		std::uint8_t* m_model = nullptr; /* CMergedMDL, 0x75C */
		c_texture* m_texture  = nullptr;
		c_texture* m_xray_texture = nullptr; /* same body, occluded ( ignorez ) passes only = what shows behind a wall */
		c_texture* m_cubemap  = nullptr;
		bool m_failed         = false;
		bool m_ready          = false;
		bool m_constructed    = false;
		bool m_standalone     = false; /* old csgo: old body is the root, no merged agent */
		bool m_warm           = false; /* preload done: model built + drawn once ( materials, animations loaded ) */
		int m_stage           = 0;

		int m_bone_map[ 256 ]{ }; /* agent bone -> animset bone, -1 = parent's */
		int m_agent_bones = 0;

		int m_seen_frame = -1;
		float m_last_render = -1.f;
		std::atomic< int > m_frame{ -1 };
		std::atomic< float > m_yaw{ 180.f };
		std::atomic< float > m_split{ 1.f - 9.f / k_width }; /* 0..1: left = visible, right = occluded. starts hard right, inset so the grab fits */
		std::atomic< unsigned int > m_clear{ 0xFF191919u };
		std::atomic< c_texture* > m_shown_texture{ nullptr };
		std::atomic< c_texture* > m_shown_xray_texture{ nullptr };
		std::atomic< bool > m_xray_ready{ false }; /* the wall target exists ( split line can be dragged ) */

		bool m_drag_split = false; /* the body drag is moving the split, not the yaw */

		std::mutex m_mutex;
		std::vector< draw_object_t > m_draw_data, m_shown;
		std::vector< draw_object_t > m_draw_data_xray, m_shown_xray;
		const void* m_shown_atlas = nullptr; /* text holds this atlas' ImFont*: install_fonts retires it */
	};
}

inline n_esp_preview::impl_t g_esp_preview{ };
