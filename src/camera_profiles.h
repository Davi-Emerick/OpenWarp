#pragma once
// Included after the add-on's Axes math. Keep all state with the frame, including
// the camera-relative arm. A late GPU submission can outlive a camera switch.
namespace views
{
enum Mode : unsigned { First, Foot, Drive, Hold };
static constexpr const char *names[] = {"First person", "Third person", "Driving", "Transition"};
static std::atomic<Mode> active{First};
static std::atomic<bool> tracking{false}, usable{false};
static Vec3 sub(Vec3 a, Vec3 b) { return {a.x-b.x,a.y-b.y,a.z-b.z}; }
static Vec3 add(Vec3 a, Vec3 b) { return {a.x+b.x,a.y+b.y,a.z+b.z}; }
static Vec3 mul(Vec3 a, double t) { return {a.x*t,a.y*t,a.z*t}; }
static double norm(Vec3 v) { return std::sqrt(dot(v,v)); }
static Vec3 local(const Axes &a, Vec3 v) { return {dot(v,a.right),dot(v,a.fwd),dot(v,a.up)}; }
static Vec3 world(const Axes &a, Vec3 v) { return add(add(mul(a.right,v.x),mul(a.fwd,v.y)),mul(a.up,v.z)); }
struct Pose
{
	Mode mode = First;
	uintptr_t id = 0;
	Vec3 arm = {}; // anchor -> eye in the camera's basis, with any shoulder offset
	bool valid = false;
	bool orbit() const { return mode == Foot || mode == Drive; }
	bool pause() const { return mode == Hold || (orbit() && !valid); }
};
static bool compatible(const Pose &a, const Pose &b)
{
	return a.valid && b.valid && a.mode == b.mode && a.id == b.id;
}
static Pose interpolate(Pose a, const Pose &b, double t)
{
	if (!compatible(a,b)) return {Hold};
	a.arm = add(mul(a.arm,1-t),mul(b.arm,t));
	return a;
}
// Keep subject translation/animation at the source picture's simulation time.
// Apply only the additional look motion to its camera. This is independent
// of the optional first-person "Movement" setting.
static Vec3 delta(const Pose &p, const Axes &drawn, const Axes &aimed)
{
	return sub(world(aimed,p.arm),world(drawn,p.arm));
}
static void displacement(const Pose &p, const Axes &drawn, const Axes &aimed, double moved[3])
{
	if (!p.valid) return;
	const Vec3 d = delta(p,drawn,aimed);
	moved[0] = d.x; moved[1] = d.y; moved[2] = d.z;
}
static bool translate(const Pose &pose, const Axes &from, const Axes &to, int32_t xyz[3])
{
	const Vec3 d = delta(pose,from,to);
	const double offsets[] = {d.x,d.y,d.z};
	int32_t out[3];
	for (int k=0;k<3;k++)
	{
		const double n = std::round(xyz[k] + offsets[k]*131072.0);
		if (!(n >= INT32_MIN && n <= INT32_MAX)) return false;
		out[k] = static_cast<int32_t>(n);
	}
	memcpy(xyz,out,sizeof(out));
	return true;
}
struct Sample
{
	Pose pose;
	Vec3 eye;
	Axes axes;
	uint64_t us;
};
struct Matcher
{
	Sample samples[16]{};
	unsigned count = 0;
	Mode last = First;
	uintptr_t previous = 0;
	void record(const Sample &s) { samples[count++ % 16] = s; }
	Pose select(const Axes &axes, Vec3 eye, uint64_t now)
	{
		Pose result;
		bool matched = false, external = false;
		for (unsigned j=0; j<count && j<16; j++)
		{
			const Sample &s = samples[(count-1-j)%16];
			if (now-s.us > 100000) continue;
			external |= s.pose.orbit() || s.pose.mode == Hold;
			if (!(norm(sub(s.eye,eye)) <= .001 && norm(sub(s.axes.fwd,axes.fwd)) <= .00018 &&
				norm(sub(s.axes.right,axes.right)) <= .00018)) continue;
			if (!matched) { result = s.pose; matched = true; }
			else if (s.pose.mode != result.mode || s.pose.id != result.id) result = {Hold};
		}
		count = 0;
		if (!matched && (external || last != First)) result = {Hold};
		if (result.mode != Hold)
		{
			if (result.orbit() && (last != result.mode || previous != result.id)) result.valid = false;
			last = result.mode;
			previous = result.id;
		}
		else previous = 0;
		return result;
	}
};
}
