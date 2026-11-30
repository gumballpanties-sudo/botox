#pragma once

/* shot stamina bar state ( m_flVelocityModifier = speed cap after a hit, 1 = full speed ). no game deps: tools/shot_stamina_test.cpp */

#include <algorithm>
#include <cmath>

namespace n_shot_bar
{
	/* = e_indicator_style ( static_assert in indicators.cpp ) */
	enum : int { k_default = 0, k_static, k_smooth, k_mitosis, k_kamidere, k_squash, k_kamibebra };

	/* m_shot_stamina_indicator_gradient */
	enum : int { k_grad_off = 0, k_grad_horizontal, k_grad_vertical, k_grad_speed };

	/* per channel lerp of packed 0xAABBGGRR ( ImU32 ), alpha too */
	inline unsigned lerp_rgba( const unsigned a, const unsigned b, float t )
	{
		t          = std::isfinite( t ) ? std::clamp( t, 0.f, 1.f ) : 0.f;
		unsigned r = 0;
		for ( int sh = 0; sh < 32; sh += 8 ) {
			const float ca = static_cast< float >( ( a >> sh ) & 0xFFu ), cb = static_cast< float >( ( b >> sh ) & 0xFFu );
			r |= static_cast< unsigned >( ca + ( cb - ca ) * t + 0.5f ) << sh;
		}
		return r;
	}

	constexpr float k_full       = 0.999f;
	constexpr float k_hit_drop   = 0.005f;
	constexpr float k_ghost_life = 0.5f;
	constexpr int k_max_ghosts   = 8;

	struct ghost_t {
		float m_born = 0.f;
		float m_fill = 0.f;
	};

	struct state_t {
		int m_style       = -1;
		float m_last_real = -1.f;
		bool m_init       = false;
		float m_prev_vm   = 1.f;

		float m_fill  = 1.f;
		float m_alpha = 0.f;
		float m_grow  = 0.f; /* width factor */
		float m_show  = 0.f; /* mitosis fade */
		float m_off   = 0.f; /* smooth slide: +1 = out at the origin side, -1 = out the far side ( drive by ), 0 = in place */
		float m_punch_age = 99.f;

		ghost_t m_ghosts[ k_max_ghosts ] = { };
		int m_n_ghosts = 0;
	};

	inline float follow( const float cur, const float want, const float dt, const float rate )
	{
		const float r = cur + ( want - cur ) * ( 1.f - std::exp( -rate * ( dt > 0.f ? dt : 0.f ) ) );
		return std::fabs( want - r ) < 1e-4f ? want : r;
	}

	inline float toward( const float cur, const float want, const float step )
	{
		return cur < want ? std::min( cur + step, want ) : std::max( cur - step, want );
	}

	/* migoo EaseOut ( back overshoot ) */
	inline float ease_out_back( const float x )
	{
		constexpr float k_back = 1.70158f;
		const float p          = x - 1.f;
		return 1.f + ( k_back + 1.f ) * p * p * p + k_back * p * p;
	}

	/* squash & stretch impulse after a hit: + = tall / thin */
	inline float punch( const float age )
	{
		return age < 1.f ? std::exp( -8.f * age ) * std::cos( 18.f * age ) : 0.f;
	}

	inline bool visible( const state_t& s )
	{
		return s.m_alpha > 0.002f || s.m_n_ghosts > 0;
	}

	/* every frame the bar is enabled ( shown or not ). returns true on a hit ( speed cap dropped, or bar just came up ) */
	inline bool step( state_t& s, const int style, float vm, const bool alive, const float real, float dt, const bool center = false, const bool drive_by = false )
	{
		if ( !( dt > 0.f ) || dt > 0.1f )
			dt = dt > 0.1f ? 0.1f : 0.f;

		/* not drawn a while ( dead, toggled off, style swap ): start clean */
		if ( style != s.m_style || real - s.m_last_real > 0.25f || real < s.m_last_real )
			s = { };
		s.m_style     = style;
		s.m_last_real = real;

		vm              = std::isfinite( vm ) ? std::clamp( vm, 0.f, 1.f ) : 1.f;
		const bool show = alive && vm < k_full;
		const bool was  = s.m_init ? s.m_alpha > 0.002f : false;
		const bool hit  = show && ( !was || vm < s.m_prev_vm - k_hit_drop );
		s.m_init        = true;
		s.m_prev_vm     = vm;

		const float want_fill = alive ? vm : s.m_fill;
		const float on        = show ? 1.f : 0.f;

		switch ( style ) {
		case k_static:
			s.m_alpha = on;
			s.m_fill  = want_fill;
			s.m_grow  = 1.f;
			break;

		case k_smooth:
			if ( center ) {
				s.m_alpha = follow( s.m_alpha, on, dt, 13.f );
				s.m_grow  = follow( s.m_grow, on, dt, 13.f );
				s.m_off   = 0.f;
			} else {
				if ( hit && s.m_alpha < 0.02f )
					s.m_off = 1.f;
				/* out fades slower than text so the slide reads */
				s.m_alpha = follow( s.m_alpha, on, dt, show ? 22.f : 8.f );
				s.m_off   = follow( s.m_off, show ? 0.f : ( drive_by ? -1.f : 1.f ), dt, 9.5f );
				s.m_grow  = 1.f;
			}
			s.m_fill = follow( s.m_fill, want_fill, dt, 9.5f );
			break;

		case k_mitosis:
		case k_squash: {
			const float speed = 4.f;
			if ( show )
				s.m_show = std::min( s.m_show + dt * speed, 1.f );
			else {
				const float r = std::sqrt( std::clamp( s.m_show, 0.f, 1.f ) ) - dt * speed;
				s.m_show      = r > 0.f ? r * r : 0.f;
			}
			s.m_grow  = follow( s.m_grow, ease_out_back( s.m_show ), dt, 20.f );
			s.m_alpha = s.m_show;
			if ( s.m_alpha <= 0.002f )
				s.m_grow = 0.f;
			s.m_fill = follow( s.m_fill, want_fill, dt, 15.f );
			if ( style == k_squash && hit )
				s.m_punch_age = 0.f;
			s.m_punch_age += dt;
			break;
		}

		case k_kamidere: {
			const float rate = 1.f - std::exp( -12.f * ( dt > 0.f ? dt : 0.016f ) );
			if ( hit && s.m_n_ghosts < k_max_ghosts )
				s.m_ghosts[ s.m_n_ghosts++ ] = { real, s.m_fill };
			s.m_alpha += ( on - s.m_alpha ) * rate;
			s.m_fill += ( want_fill - s.m_fill ) * rate;
			s.m_grow = 1.f;
			break;
		}

		case k_kamibebra:
			s.m_alpha = show ? follow( s.m_alpha, 1.f, dt, 10.f ) : toward( s.m_alpha, 0.f, dt * 2.35f );
			s.m_fill  = follow( s.m_fill, want_fill, dt, 8.5f * 0.96f );
			s.m_grow  = 1.f;
			break;

		default:
			s.m_alpha = toward( s.m_alpha, on, dt * 3.f );
			s.m_fill  = follow( s.m_fill, want_fill, dt, 15.f );
			s.m_grow  = 1.f;
			break;
		}

		/* ghosts age out in any style ( kamidere only spawns them ) */
		int n = 0;
		for ( int i = 0; i < s.m_n_ghosts; ++i )
			if ( real - s.m_ghosts[ i ].m_born >= 0.f && real - s.m_ghosts[ i ].m_born < k_ghost_life )
				s.m_ghosts[ n++ ] = s.m_ghosts[ i ];
		s.m_n_ghosts = n;

		if ( s.m_alpha < 0.f )
			s.m_alpha = 0.f;
		return hit;
	}
}
