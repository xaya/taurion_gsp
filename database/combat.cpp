/*
    GSP for the Taurion blockchain game
    Copyright (C) 2020  Autonomous Worlds Ltd

    This program is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.

    This program is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with this program.  If not, see <https://www.gnu.org/licenses/>.
*/

#include "combat.hpp"

#include <glog/logging.h>

#include <algorithm>

namespace pxd
{

namespace
{

/**
 * Returns true if each attack has the same target (or none) in both lists.
 * This is done for each fighter with targets in every round of target
 * selection, and is much faster than comparing the protos with
 * MessageDifferencer.
 */
bool
SameTargets (const proto::AttackTargets& a, const proto::AttackTargets& b)
{
  if (a.attacks_size () != b.attacks_size ())
    return false;

  for (int i = 0; i < a.attacks_size (); ++i)
    {
      const auto& x = a.attacks (i);
      const auto& y = b.attacks (i);
      if (x.has_id () != y.has_id ())
        return false;
      if (x.has_id () && (x.type () != y.type () || x.id () != y.id ()))
        return false;
    }

  return true;
}

} // anonymous namespace

constexpr HexCoord::IntT CombatEntity::NO_ATTACKS;

CombatEntity::CombatEntity (Database& d)
  : db(d), isNew(true),
    friendlyTargets(false), oldCanRegen(false),
    isDirty(true)
{
  hp.SetToDefault ();
  regenData.SetToDefault ();
  targets.SetToDefault ();
}

void
CombatEntity::SetFullFields (Database::RowWriter& row) const
{
  row.SetProto ("regendata", regenData);

  const auto attackRange = FindAttackRange (GetCombatData (), false);
  if (attackRange == NO_ATTACKS)
    row.SetNull ("attackrange");
  else
    row.Set ("attackrange", attackRange);

  const auto friendlyRange = FindAttackRange (GetCombatData (), true);
  if (friendlyRange == NO_ATTACKS)
    row.SetNull ("friendlyrange");
  else
    row.Set ("friendlyrange", friendlyRange);
}

void
CombatEntity::SetFields (Database::RowWriter& row, const bool all) const
{
  const bool canRegen = GetNewCanRegen ();

  if (all || hp.IsDirty ())
    row.SetProto ("hp", hp);
  if (all || isDirty)
    row.Set ("friendlytargets", friendlyTargets);
  if (all || canRegen != oldCanRegen)
    row.Set ("canregen", canRegen);

  if (all || targets.IsDirty ())
    {
      if (HasTargets ())
        row.SetProto ("targets", targets);
      else
        row.SetNull ("targets");
    }
}

bool
CombatEntity::GetNewCanRegen () const
{
  if (hp.IsDirty () || regenData.IsDirty ())
    return ComputeCanRegen (hp.Get (), regenData.Get ());
  return oldCanRegen;
}

void
CombatEntity::Validate () const
{
#ifdef ENABLE_SLOW_ASSERTS

  if (!isNew && !IsDirtyCombatData ())
    {
      const auto& cd = GetCombatData ();
      CHECK_EQ (oldAttackRange, FindAttackRange (cd, false));
      CHECK_EQ (oldFriendlyRange, FindAttackRange (cd, true));
    }

  /* The targets are matched up to the attacks by index.  */
  if (HasTargets ())
    CHECK_EQ (GetTargets ().attacks_size (), GetCombatData ().attacks_size ());

  if (!regenData.IsDirty () && !hp.IsDirty ())
    CHECK_EQ (oldCanRegen, ComputeCanRegen (hp.Get (), regenData.Get ()));

#endif // ENABLE_SLOW_ASSERTS
}

void
CombatEntity::ClearTargets ()
{
  if (HasTargets ())
    targets.Mutable ().Clear ();
}

void
CombatEntity::SetTargets (const proto::AttackTargets& t)
{
  const auto& entries = t.attacks ();
  if (std::none_of (entries.begin (), entries.end (),
                    [] (const proto::TargetId& e) { return e.has_id (); }))
    {
      ClearTargets ();
      return;
    }

  /* Keeping the same targets does not need a database update.  */
  if (!SameTargets (targets.Get (), t))
    targets.Mutable () = t;
}

HexCoord::IntT
CombatEntity::GetAttackRange (const bool friendly) const
{
  CHECK (!isNew);
  CHECK (!IsDirtyCombatData ());

  return friendly ? oldFriendlyRange : oldAttackRange;
}

bool
CombatEntity::ComputeCanRegen (const proto::HP& hp,
                               const proto::RegenData& regen)
{
  if (regen.regeneration_mhp ().shield () > 0
        && hp.shield () < regen.max_hp ().shield ())
    return true;

  if (regen.regeneration_mhp ().armour () > 0
        && hp.armour () < regen.max_hp ().armour ())
    return true;

  return false;
}

HexCoord::IntT
CombatEntity::FindAttackRange (const proto::CombatData& cd, const bool friendly)
{
  HexCoord::IntT res = NO_ATTACKS;
  for (const auto& attack : cd.attacks ())
    {
      if (attack.friendlies () != friendly)
        continue;

      HexCoord::IntT cur;
      if (attack.has_range ())
        cur = attack.range ();
      else
        {
          CHECK (attack.has_area ());
          cur = attack.area ();
        }

      if (res == NO_ATTACKS || cur > res)
        res = cur;
    }

  return res;
}

} // namespace pxd
