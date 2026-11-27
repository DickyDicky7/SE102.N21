#include "Soldier.h"

SoldierLayDownState::SoldierLayDownState() : SoldierState()
{
}

SoldierLayDownState::~SoldierLayDownState()
{
}

void SoldierLayDownState::Exit(Soldier& soldier)
{
}

void SoldierLayDownState::Enter(Soldier& soldier)
{
	// Lying down does not fire on entry; Update fires once the firing interval
	// since the soldier's last shot has passed.  That timestamp lives on the
	// Soldier, so one that has not fired within the interval (e.g. coming from a
	// run) shoots on the first Update, while one coming straight from
	// SoldierShootState - whose Enter just fired - waits out the interval
	// instead of firing a second shot at once.
	soldier.SetVX(+Constants::Enemies::Soldier::PARK_VELOCITY);
	soldier.SetAX(+Constants::Enemies::Soldier::PARK_ACCELERATION);
	soldier.SetVY(+Constants::Enemies::Soldier::PARK_VELOCITY);
	soldier.SetAY(+Constants::Enemies::Soldier::PARK_ACCELERATION);
}

void SoldierLayDownState::Render(Soldier& soldier)
{
	soldier.SetAnimation(SOLDIER_ANIMATION_ID::LAY_DOWN, soldier.GetPosition(), soldier.GetMovingDirection(), soldier.GetAngle());
}

SoldierState* SoldierLayDownState::Update(Soldier& soldier)
{
	ULONGLONG now = GetTickCount64();
	if (now - soldier.GetLastFireTime() > soldier.GetFiringRate())
	{
		soldier.Fire();
		soldier.SetLastFireTime(now);
	}
	return nullptr;
}

SoldierState* SoldierLayDownState::HandleInput(Soldier& soldier, Input& input)
{
	return nullptr;
}

float SoldierLayDownState::GetGunMountOffsetRatio() const
{
	return Constants::Enemies::Soldier::GUN_MOUNT_OFFSET_RATIO_PRONE;
}

bool SoldierLayDownState::IsLayingDown() const
{
	return true;
}
