#pragma once
#include <cmath>

namespace combat {
template<class Point>
bool validVelocity(const Point& v)
{
    const float speed2=v.x*v.x+v.y*v.y+v.z*v.z;
    return std::isfinite(speed2) && speed2>0;
}

template<class Point>
bool predictAim(Point origin, Point target, Point motion, float gravity, Point& velocity)
{
    if (!validVelocity(velocity) || !std::isfinite(gravity)) return false;
    const double x=double(target.x)-origin.x, y=double(target.y)-origin.y, z=double(target.z)-origin.z;
    const double vx=motion.x, vy=motion.y, vz=motion.z;
    const double speed2=double(velocity.x)*velocity.x+double(velocity.y)*velocity.y+double(velocity.z)*velocity.z;
    const double a=vx*vx+vy*vy+vz*vz-speed2, b=2*(x*vx+y*vy+z*vz), c=x*x+y*y+z*z;
    if (!(c>0) || !std::isfinite(c) || !std::isfinite(a) || !std::isfinite(b)) return false;
    double time=0;
    if (a==0) {
        if (b>=0) return false;
        time=-c/b;
    } else {
        const double disc=b*b-4*a*c;
        if (disc<0) return false;
        const double q=-0.5*(b+std::copysign(std::sqrt(disc),b));
        if (q==0) return false;
        time=q/a;
        if (c/q>0 && (time<=0 || c/q<time)) time=c/q;
    }
    if (!(time>0) || !std::isfinite(time)) return false;
    // Refine the straight-line intercept for arrow drop, preserving launch speed.
    const double g=gravity;
    for (int i=0;g!=0 && i<10;++i) {
        const double u=x+vx*time,v=y+vy*time,w=z+vz*time+0.5*g*time*time;
        const double error=u*u+v*v+w*w-speed2*time*time;
        if (std::abs(error)<=1e-7*speed2*time*time) break;
        const double slope=2*(u*vx+v*vy+w*(vz+g*time)-speed2*time);
        if (slope==0) return false;
        time-=error/slope;
        if (!(time>0) || !std::isfinite(time)) return false;
    }
    const double dx=vx+x/time,dy=vy+y/time,dz=vz+z/time+0.5*g*time;
    const double result=dx*dx+dy*dy+dz*dz;
    if (!std::isfinite(result) || std::abs(result-speed2)>1e-5*speed2) return false;
    Point candidate{float(dx),float(dy),float(dz)};
    if (!validVelocity(candidate)) return false;
    velocity=candidate;
    return true;
}
}
