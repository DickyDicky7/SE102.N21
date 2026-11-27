#include "Soldier.h"

SoldierShootState::SoldierShootState() : SoldierState()
{
}

SoldierShootState::~SoldierShootState()
{
}

void SoldierShootState::Exit(Soldier& soldier)
{
}

void SoldierShootState::Enter(Soldier& soldier)
{
	// Fire on entry only if the firing interval since the soldier's last shot
	// has passed, mirroring SoldierLayDownState: a soldier that just fired while
	// prone and stands up (target stepped past DETECT_DISTANCE) must not fire a
	// second shot at once. One that has not fired recently still shoots on entry.
	const ULONGLONG now = GetTickCount64();
	if (now - soldier.GetLastFireTime() >= soldier.GetFiringRate())
	{
		soldier.Fire();
		soldier.SetLastFireTime(now);
	}
	soldier.SetVX(+Constants::Enemies::Soldier::PARK_VELOCITY);
	soldier.SetAX(+Constants::Enemies::Soldier::PARK_ACCELERATION);
	soldier.SetVY(+Constants::Enemies::Soldier::PARK_VELOCITY);
	soldier.SetAY(+Constants::Enemies::Soldier::PARK_ACCELERATION);
}

void SoldierShootState::Render(Soldier& soldier)
{
	soldier.SetAnimation(SOLDIER_ANIMATION_ID::SHOOT, soldier.GetPosition(), soldier.GetMovingDirection(), soldier.GetAngle());
}

SoldierState* SoldierShootState::Update(Soldier& soldier)
{
	ULONGLONG now = GetTickCount64();
	if (now - soldier.GetLastFireTime() >= soldier.GetFiringRate())
	{
		soldier.Fire();
		soldier.SetLastFireTime(now);
	}
	return nullptr;
}

SoldierState* SoldierShootState::HandleInput(Soldier& soldier, Input& input)
{
	return nullptr;
}

float SoldierShootState::GetGunMountOffsetRatio() const
{
	return Constants::Enemies::Soldier::GUN_MOUNT_OFFSET_RATIO_STANDING;
}

bool SoldierShootState::IsShooting() const
{
	return true;
}
