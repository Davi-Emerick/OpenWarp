#pragma once
// Cyberpunk 2077 PC 2.51 only. Call the normal camera functions exactly once.
// Keep numeric snapshots only. No game object is dereferenced outside its own callback.
namespace views
{
static Matcher matcher;
static std::mutex camera_lock;
static std::atomic<unsigned> seen[4]{}, accepted[4]{}, ready[4]{}, displayed[4]{};
static void report()
{
	if (!tracking.load()) return;
	for (auto m : {First, Foot, Drive, Hold})
	{
		const unsigned calls = seen[m].exchange(0), poses = accepted[m].exchange(0),
			resolved = ready[m].exchange(0), pictures = displayed[m].exchange(0);
		if (calls || poses || pictures)
			say("Frame Warp camera: %s, %u getters, %u handoffs, %u usable, %u pictures warped, Draw Ahead %.2f",
				names[m], calls, poses, resolved, pictures, g_ahead_share.load());
	}
}
static Vec3 position(const uint8_t *where)
{
	int32_t p[3];
	memcpy(p,where,sizeof(p));
	return {p[0]/131072.,p[1]/131072.,p[2]/131072.};
}
static Vec3 triple(const uint8_t *where)
{
	float v[3];
	memcpy(v,where,sizeof(v));
	return vec(v);
}
struct Stage
{
	uintptr_t id = 0;
	uint64_t us = 0;
	Vec3 pivot = {};
	double distance = 0;
};
static Stage stages[2];
using Getter = uintptr_t(uint8_t *,uint8_t *);
static Getter *foot_matrix, *vehicle_solve;
static Getter *original[4];
// The component transform carries the current pivot, including its configured
// offset. Neither the target distance nor the parent origin is a pivot.
static uintptr_t read_matrix(uint8_t *obj, uint8_t *out)
{
	const auto result = foot_matrix(obj,out);
	std::lock_guard<std::mutex> lock(camera_lock);
	stages[0] = {uintptr_t(obj), now_us(), triple(out+48), 0};
	return result;
}
static uintptr_t read_vehicle(uint8_t *obj, uint8_t *args)
{
	const Vec3 anchor = triple(args+0x30);
	const auto result = vehicle_solve(obj,args);
	float length;
	memcpy(&length,obj+0x4d4,4);
	std::lock_guard<std::mutex> lock(camera_lock);
	stages[1] = {uintptr_t(obj), now_us(), anchor, length};
	return result;
}
template<Mode mode>
static uintptr_t read_pose(uint8_t *iface, uint8_t *out)
{
	const auto result = original[mode](iface,out);
	if (!tracking.load()) return result;
	seen[mode].fetch_add(1,std::memory_order_relaxed);
	const uintptr_t identity = uintptr_t(iface)-0x120;
	float q[4];
	memcpy(q,out+16,sizeof(q));
	const double rotation[] = {q[0],q[1],q[2],q[3]};
	const Axes axes = axes_of(rotation);
	const Vec3 eye = position(out);
	Pose pose{mode,identity};
	std::lock_guard<std::mutex> lock(camera_lock);
	const uint64_t now = now_us();
	if constexpr (mode == Foot || mode == Drive)
	{
		const Stage &s = stages[mode == Foot ? 0 : 1];
		if (s.id == identity && now-s.us <= 100000)
		{
			if constexpr (mode == Drive)
			{
				pose.arm = local(axes,sub(eye,s.pivot));
				// A second camera stage can override the solver's result.
				// Reject that case unless the final radius still matches.
				pose.valid = std::fabs(norm(pose.arm)-s.distance) <= .003;
			}
			else
			{
				// Both operands are parent-local. Express their difference
				// in the local camera basis, cancelling the parent transform.
				const Axes basis{triple(iface+0x280),triple(iface+0x2a0),triple(iface+0x290)};
				const Vec3 relative = sub(triple(iface+0x2b0),s.pivot);
				pose.arm = local(basis,relative);
				pose.valid = norm(sub(world(basis,pose.arm),relative)) < .001 &&
					std::fabs(norm(basis.right)-1) < .001 && std::fabs(norm(basis.up)-1) < .001 &&
					std::fabs(norm(basis.fwd)-1) < .001;
			}
			pose.valid = pose.valid && pose.arm.y < -.01 && norm(pose.arm) < 100;
		}
	}
	matcher.record({pose,eye,axes,now});
	return result;
}
static Pose resolve(const Axes &axes, const uint8_t *position_bytes, uint64_t now)
{
	if (!tracking.load()) return {};
	std::lock_guard<std::mutex> lock(camera_lock);
	const auto pose = matcher.select(axes,position(position_bytes),now);
	accepted[pose.mode].fetch_add(1,std::memory_order_relaxed);
	if (!pose.pause()) ready[pose.mode].fetch_add(1,std::memory_order_relaxed);
	return pose;
}
static void install()
{
	if (!g_set_frame_camera) return;
	auto base = reinterpret_cast<uint8_t *>(GetModuleHandleW(nullptr));
	auto nt = reinterpret_cast<IMAGE_NT_HEADERS *>(base+reinterpret_cast<IMAGE_DOS_HEADER *>(base)->e_lfanew);
	const auto unsupported = [] { say("Frame Warp: camera tracking unavailable for this build. Keeping first person."); };
	if (nt->FileHeader.TimeDateStamp != 0x6b0dcf48 || nt->OptionalHeader.SizeOfImage != 0x6bbf000)
		return unsupported();
	struct Entry { unsigned slot, rva; Getter **saved; Getter *read; };
	// Only the vehicle TPP interface gets a callback. Its cinematic sibling
	// shares a getter but has a separate interface.
	const Entry entries[] = {
		{0x47971c0+0x370,0x2029650,&foot_matrix,read_matrix},
		{0x47ae358+0x20,0x187d290,&original[First],read_pose<First>},
		{0x4797120+0x20,0x2026eb0,&original[Foot],read_pose<Foot>},
		{0x482abc8+0x20,0x26577b0,&original[Drive],read_pose<Drive>},
		{0x4829a70+0x20,0x26577b0,&original[Hold],read_pose<Hold>}
	};
	for (const auto &e : entries)
		if (*reinterpret_cast<uintptr_t *>(base+e.slot) != uintptr_t(base+e.rva)) return unsupported();
	const uint8_t vehicle_start[] = {0x48,0x8b,0xc4,0x48,0x89,0x58,0x20,0x55,0x56,0x57,0x48,0x8d,0x68,0xc8};
	if (memcmp(base+0x265f770,vehicle_start,sizeof(vehicle_start))) return unsupported();
	if (!divert(base+0x265f770,sizeof(vehicle_start),reinterpret_cast<void *>(read_vehicle),reinterpret_cast<void **>(&vehicle_solve)))
		return unsupported();
	for (const auto &e : entries)
	{
		auto slot = reinterpret_cast<void **>(base+e.slot);
		DWORD old,ignored;
		*e.saved = reinterpret_cast<Getter *>(base+e.rva);
		if (!VirtualProtect(slot,sizeof(void *),PAGE_READWRITE,&old)) return unsupported();
		auto expected = reinterpret_cast<void *>(*e.saved);
		const auto was = InterlockedCompareExchangePointer(slot,reinterpret_cast<void *>(e.read),expected);
		VirtualProtect(slot,sizeof(void *),old,&ignored);
		if (was != expected) return unsupported();
	}
	tracking.store(true);
	say("Frame Warp: 2.51 camera tracking ready. Checking native poses against render handoffs.");
}
}
