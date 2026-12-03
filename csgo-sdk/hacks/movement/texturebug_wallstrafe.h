#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace n_tb::wallstrafe
{
	constexpr float k_speed_tolerance = 0.05f;
	inline bool retains_speed( float before, float after )
	{
		return std::isfinite( before ) && std::isfinite( after ) && after + k_speed_tolerance >= before;
	}

	struct wish_t {
		float into = 0.f, along = 0.f, gain = 0.f;
	};


    namespace detail
    {
        using polynomial_t=std::array<double,5>;
        struct roots_t {
            std::array<double,8> values{};
            int count=0;
            void add(double x,double low,double high) {
                if(!std::isfinite(x) || x<low || x>high)return;
                for(int i=0;i<count;++i)
                    if(std::fabs(x-values[i])<=16*std::numeric_limits<double>::epsilon()*(std::max)(std::fabs(x),std::fabs(values[i])))return;
                if(count<int(values.size()))values[count++]=x;
            }
        };
        inline double value(const polynomial_t& p,int degree,double x) {
            double v=p[degree];for(int i=degree-1;i>=0;--i)v=v*x+p[i];return v;
        }
        inline double roundoff(const polynomial_t& p,int degree,double x) {
            double v=std::fabs(p[degree]);
            for(int i=degree-1;i>=0;--i)v=v*std::fabs(x)+std::fabs(p[i]);
            return v*(32*std::numeric_limits<double>::epsilon());
        }
        // Derivative roots divide a polynomial into monotone intervals. Isolate
        // every real root there, including tangencies, rather than sampling angles.
        // Degree is at most four; storage, recursion and iteration counts are bounded.
        inline roots_t roots(polynomial_t p,int degree,double low,double high) {
            roots_t result;
            while(degree>0 && p[degree]==0) --degree;
            if(degree==0 || high<low)return result;
            double scale=0;for(int i=0;i<=degree;++i)scale=(std::max)(scale,std::fabs(p[i]));
            if(!std::isfinite(scale) || scale==0)return result;
            for(int i=0;i<=degree;++i)p[i]/=scale;
            if(degree==1){result.add(-p[0]/p[1],low,high);return result;}
            polynomial_t derivative{};
            for(int i=1;i<=degree;++i)derivative[i-1]=i*p[i];
            const auto critical=roots(derivative,degree-1,low,high);
            std::array<double,10> points{};int count=0;points[count++]=low;
            for(int i=0;i<critical.count;++i)if(critical.values[i]>low&&critical.values[i]<high)points[count++]=critical.values[i];
            points[count++]=high;
            for(int i=0;i<count;++i) {
                const double v=value(p,degree,points[i]);
                if(v==0 || (i>0 && i<count-1 && std::fabs(v)<=roundoff(p,degree,points[i])))result.add(points[i],low,high);
            }
            for(int i=1;i<count;++i) {
                double a=points[i-1],b=points[i],va=value(p,degree,a),vb=value(p,degree,b);
                if(va==0 || vb==0 || ((va<0)==(vb<0)))continue;
                double closest=std::fabs(va)<std::fabs(vb)?a:b;
                double residual=(std::min)(std::fabs(va),std::fabs(vb));
                for(int iteration=0;iteration<128;++iteration) {
                    // Alternate interpolation and bisection: interpolation finds
                    // roots extremely near an endpoint without angular quantization.
                    double x=iteration%2?a+(b-a)*.5:a+(b-a)*(std::fabs(va)/(std::fabs(va)+std::fabs(vb)));
                    if(!(x>a && x<b))x=a+(b-a)*.5;
                    if(x==a || x==b)break;
                    const double vx=value(p,degree,x);
                    if(std::fabs(vx)<residual){closest=x;residual=std::fabs(vx);}
                    if(vx==0){closest=x;break;}
                    if((vx<0)==(va<0)){a=x;va=vx;}else{b=x;vb=vx;}
                }
                // At a very small root, interpolation can already be accurate
                // before the whole bracket collapses. Retain that evaluated
                // root instead of replacing it with a distant final midpoint.
                result.add(closest,low,high);
            }
            std::sort(result.values.begin(),result.values.begin()+result.count);
            return result;
        }
        inline void unit(double t,double& normal,double& along) {
            const double denominator=1+t*t;
            normal=(1-t*t)/denominator;along=2*t/denominator;
        }
    }

    // Maximize G(theta)=sin(theta)*clamp(C-vn*cos(theta)-vt*sin(theta),0,A),
    // C=min(wishspeed,30), A=acceleration*wishspeed. Every maximum is an
    // endpoint, an acceleration-cap transition, or an unsaturated stationary
    // point. tan(theta/2) converts those equations into polynomials of degree <=4.
    // Engine prediction still validates the same three inputs against real geometry.
    inline std::array<wish_t,3> candidates(float into_velocity,float along_velocity,float wishspeed,float acceleration)
    {
        std::array<wish_t,3> result{};
        if(!std::isfinite(into_velocity) || !std::isfinite(along_velocity) || !std::isfinite(wishspeed) ||
           !std::isfinite(acceleration) || wishspeed<=0 || acceleration<=0)return result;
        const double vn=into_velocity,vt=along_velocity,C=(std::min)(double(wishspeed),30.0),A=double(acceleration)*wishspeed;
        double best_gain=0,best_t=0;
        const auto gain=[&](double normal,double along){return (std::min)(A,(std::max)(0.0,C-vn*normal-vt*along))*along;};
        const auto consider=[&](double t) {
            double normal,along;detail::unit(t,normal,along);const double g=gain(normal,along);
            if(g>best_gain){best_gain=g;best_t=t;}
        };
        consider(0);consider(1);
        const auto stationary=detail::roots({C-vn,-4*vt,6*vn,4*vt,-(C+vn)},4,0,1);
        for(int i=0;i<stationary.count;++i)consider(stationary.values[i]);
        // C-vn*cos(theta)-vt*sin(theta)=A.
        const auto capped=detail::roots({C-A-vn,-2*vt,C-A+vn,0,0},2,0,1);
        for(int i=0;i<capped.count;++i)consider(capped.values[i]);
        if(best_gain<=0)return result;
        double normal,along;detail::unit(best_t,normal,along);
        result[0]={float(normal),float(along),float(best_gain)};
        const double angle=2*std::atan(best_t),offset=.008726646259971648;
        for(int i=1;i<3;++i) {
            const double a=std::clamp(angle+(i==1?-offset:offset),0.0,1.5707963267948966);
            const double n=std::cos(a),t=std::sin(a);
            result[i]={float((std::max)(0.0,n)),float(t),float(gain(n,t))};
        }
        return result;
    }

    // Preserve the requested normal acceleration d while maximizing the
    // retained tangential acceleration |d|*tan(theta). It increases with theta,
    // so its maximum is the last feasible boundary under the wishspeed and
    // 30-unit air cap. Catch/stance checks and native validation remain unchanged.
    inline wish_t aligned_wish(float into_velocity,float along_velocity,float normal_delta,float wishspeed,float acceleration)
    {
        wish_t best{};
        if(!std::isfinite(into_velocity) || !std::isfinite(along_velocity) || !std::isfinite(normal_delta) ||
           !std::isfinite(wishspeed) || !std::isfinite(acceleration) || wishspeed<=0 || acceleration<=0 || std::fabs(normal_delta)<1e-5f)return best;
        const double sign=normal_delta<0?-1.0:1.0,m=std::fabs(double(normal_delta)),vn=sign*into_velocity,vt=along_velocity;
        const double W=wishspeed,k=acceleration,C=(std::min)(W,30.0),min_cos=m/(k*W);
        if(min_cos>1)return best;
        double best_gain=-1;
        const auto consider=[&](double normal,double along) {
            if(normal<=0)return false;
            const double add=m/normal,dot=vn*normal+vt*along;
            const double speed=(std::max)(add/k,add+dot);
            // Include the uncancelled dot-product terms: a boundary can have
            // a small sum even when both velocity projections are large.
            const double tolerance=128*std::numeric_limits<double>::epsilon()*(std::max)({1.0,C,std::fabs(add),std::fabs(vn*normal)+std::fabs(vt*along)});
            if(add+dot>C+tolerance || speed>W+tolerance)return false;
            const double g=add*along;
            if(g>best_gain){best_gain=g;const double s=(std::min)(W,speed);best={float(sign*normal*s),float(along*s),float(g)};}
            return true;
        };
        const double max_sin=std::sqrt((std::max)(0.0,1-min_cos*min_cos));
        consider(1,0);
        if(consider(min_cos,max_sin))return best;
        const double limit=max_sin/(1+min_cos);
        // (m/cos(theta)+vn*cos(theta)+vt*sin(theta)-C)*cos(theta)=0.
        const auto boundaries=detail::roots({m+vn-C,2*vt,2*(m-vn),-2*vt,m+vn+C},4,0,limit);
        for(int i=0;i<boundaries.count;++i) {
            const double root=boundaries.values[i];double n,t;detail::unit(root,n,t);
            if(consider(n,t))continue;
            // The polynomial is multiplied by cos(theta). Close to pi/2,
            // converting its root back can magnify the last double rounding
            // error. Move to the feasible side by a bounded roundoff interval,
            // then bisect back to the boundary; never widen the air cap.
            const double error=64*std::numeric_limits<double>::epsilon()*std::fabs(root);
            for(double direction:{-1.0,1.0}) {
                double feasible=std::clamp(root+direction*error,0.0,limit),outside=root;
                detail::unit(feasible,n,t);if(!consider(n,t))continue;
                for(int iteration=0;iteration<64;++iteration) {
                    const double middle=feasible+(outside-feasible)*.5;
                    if(middle==feasible || middle==outside)break;
                    detail::unit(middle,n,t);
                    if(consider(n,t))feasible=middle;else outside=middle;
                }
            }
        }
        return best;
    }

	inline float direction( float input_along, float velocity_along )
	{
		const float desired = std::fabs( input_along ) > 1.f ? input_along : velocity_along;
		return desired < 0.f ? -1.f : 1.f;
	}

	// Remember only movement, so preserving a predicted command never restores
	// stale shooting buttons or changes the player's camera/aim angles.
	struct owned_move_t {
		int command_number = -1, buttons = 0;
		float yaw = 0.f, forward = 0.f, side = 0.f, up = 0.f;

		void clear( ) { command_number = -1; }

		template< typename Cmd > void capture( const Cmd& cmd )
		{
			command_number = cmd.m_command_number;
			buttons = cmd.m_buttons;
			yaw = cmd.m_view_point.m_y;
			forward = cmd.m_forward_move;
			side = cmd.m_side_move;
			up = cmd.m_up_move;
		}

		template< typename Cmd > bool apply( Cmd& cmd, int movement_mask ) const
		{
			if ( command_number < 0 || cmd.m_command_number != command_number || !std::isfinite( cmd.m_view_point.m_y ) )
				return false;
			const float delta = ( cmd.m_view_point.m_y - yaw ) * 0.017453292519943295f;
			const float c = std::cos( delta ), s = std::sin( delta );
			cmd.m_forward_move = c * forward - s * side;
			cmd.m_side_move = s * forward + c * side;
			cmd.m_up_move = up;
			cmd.m_buttons = ( cmd.m_buttons & ~movement_mask ) | ( buttons & movement_mask );
			return true;
		}
	};
}
