/*
    GSP for the Taurion blockchain game
    Copyright (C) 2020-2026  Autonomous Worlds Ltd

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

#include "buildings.hpp"

#include "mining.hpp"
#include "movement.hpp"
#include "protoutils.hpp"
#include "spawn.hpp"

#include "hexagonal/ring.hpp"
#include "mapdata/regionmap.hpp"
#include "proto/config.pb.h"
#include "proto/roconfig.hpp"

#include <glog/logging.h>

namespace pxd
{

namespace
{

/**
 * Transforms a coordinate given relative to a building (like its shape
 * tiles) onto the map, based on the building's centre and shape trafo.
 */
HexCoord
TransformTile (const proto::HexCoord& pb,
               const proto::ShapeTransformation& trafo, const HexCoord& pos)
{
  return CoordFromProto (pb).RotateCW (trafo.rotation_steps ()) + pos;
}

} // anonymous namespace

std::vector<HexCoord>
GetBuildingShape (const std::string& type,
                  const proto::ShapeTransformation& trafo,
                  const HexCoord& pos, const RoConfig& cfg)
{
  const auto& roData = cfg.Building (type);

  std::vector<HexCoord> res;
  res.reserve (roData.shape_tiles ().size ());
  for (const auto& pbTile : roData.shape_tiles ())
    res.push_back (TransformTile (pbTile, trafo, pos));

  return res;
}

std::vector<HexCoord>
GetBuildingShape (const Building& b, const Context& ctx)
{
  return GetBuildingShape (b.GetType (), b.GetProto ().shape_trafo (),
                           b.GetCentre (), ctx.RoConfig ());
}

void
GetGateway (const std::string& type, const proto::ShapeTransformation& trafo,
            const HexCoord& pos, const RoConfig& cfg,
            HexCoord& centre, unsigned& radius)
{
  const auto& roData = cfg.Building (type);
  if (!roData.has_gateway ())
    {
      centre = pos;
      radius = roData.enter_radius ();
      return;
    }

  centre = TransformTile (roData.gateway ().centre (), trafo, pos);
  radius = roData.gateway ().radius ();
}

void
GetGateway (const Building& b, const Context& ctx,
            HexCoord& centre, unsigned& radius)
{
  GetGateway (b.GetType (), b.GetProto ().shape_trafo (), b.GetCentre (),
              ctx.RoConfig (), centre, radius);
}

std::vector<HexCoord>
GetGatewayTiles (const std::string& type,
                 const proto::ShapeTransformation& trafo,
                 const HexCoord& pos, const RoConfig& cfg)
{
  std::vector<HexCoord> res;
  if (!cfg.Building (type).has_gateway ())
    return res;

  HexCoord centre;
  unsigned radius;
  GetGateway (type, trafo, pos, cfg, centre, radius);
  for (unsigned r = 0; r <= radius; ++r)
    for (const auto& c : L1Ring (centre, r))
      res.push_back (c);

  return res;
}

bool
CanPlaceBuilding (const std::string& type,
                  const proto::ShapeTransformation& trafo,
                  const HexCoord& pos,
                  const DynObstacles& dyn, const Context& ctx)
{
  RegionMap::IdT region = RegionMap::OUT_OF_MAP;
  for (const auto& c : GetBuildingShape (type, trafo, pos, ctx.RoConfig ()))
    {
      if (!ctx.Map ().IsPassable (c))
        {
          VLOG (1) << "Position " << c << " is not passable in the base map";
          return false;
        }
      if (ctx.Map ().SafeZones ().IsNoCombat (c))
        {
          VLOG (1) << "Position " << c << " is a no-combat zone, can't build";
          return false;
        }
      if (!dyn.IsFree (c))
        {
          VLOG (1) << "Position " << c << " has a dynamic obstacle";
          return false;
        }
      if (dyn.IsGateway (c))
        {
          VLOG (1) << "Position " << c << " is in a building's gateway";
          return false;
        }

      const auto curRegion = ctx.Map ().Regions ().GetRegionId (c);
      CHECK_NE (curRegion, RegionMap::OUT_OF_MAP);

      if (region == RegionMap::OUT_OF_MAP)
        region = curRegion;
      else if (region != curRegion)
        {
          VLOG (1)
              << "Position " << c << " has region " << curRegion
              << ", while other parts are on region " << region;
          return false;
        }
    }

  return true;
}

void
InitialiseBuildings (Database& db, const xaya::Chain chain)
{
  LOG (INFO) << "Adding initial ancient buildings to the map...";
  BuildingsTable tbl(db);

  const RoConfig cfg(chain);
  for (const auto& ib : cfg->initial_buildings ())
    {
      auto b = tbl.CreateNew (ib.type (), "", Faction::ANCIENT);
      b->SetCentre (CoordFromProto (ib.centre ()));
      auto& pb = b->MutableProto ();
      *pb.mutable_shape_trafo () = ib.shape_trafo ();
      pb.mutable_age_data ()->set_founded_height (0);
      pb.mutable_age_data ()->set_finished_height (0);
      UpdateBuildingStats (*b, cfg);
    }
}

void
MaybeStartBuildingConstruction (Building& b, OngoingsTable& ongoings,
                                const Context& ctx)
{
  CHECK (b.GetProto ().has_foundation ());
  if (b.GetProto ().has_ongoing_construction ())
    return;

  const auto& roData = ctx.RoConfig ().Building (b.GetType ());
  CHECK (roData.has_construction ());

  const Inventory cInv(b.GetProto ().construction_inventory ());
  for (const auto& entry : roData.construction ().full_building ())
    if (entry.second > cInv.GetFungibleCount (entry.first))
      return;

  auto op = ongoings.CreateNew (ctx.Height ());
  op->SetHeight (ctx.Height () + roData.construction ().blocks ());
  CHECK_GT (op->GetHeight (), ctx.Height ());
  op->SetBuildingId (b.GetId ());
  op->MutableProto ().mutable_building_construction ();
  b.MutableProto ().set_ongoing_construction (op->GetId ());

  LOG (INFO)
      << "Started construction of building " << b.GetId ()
      << ": ongoing ID " << op->GetId ();
}

void
UpdateBuildingStats (Building& b, const RoConfig& cfg)
{
  const auto& roData = cfg.Building (b.GetType ());
  const proto::BuildingData::AllCombatData* data;

  if (b.GetProto ().foundation ())
    data = &roData.foundation ();
  else
    data = &roData.full_building ();

  /* The targets belong to the attacks that are replaced.  */
  b.ClearTargets ();
  b.SetFriendlyTargets (false);

  *b.MutableProto ().mutable_combat_data () = data->combat_data ();
  b.MutableRegenData () = data->regen_data ();
  b.MutableHP () = data->regen_data ().max_hp ();
}

void
EnterBuilding (Character& c, const Building& b, DynObstacles& dyn)
{
  dyn.RemoveVehicle (c.GetPosition ());
  c.SetBuildingId (b.GetId ());
  c.ClearTargets ();
  c.SetFriendlyTargets (false);
  c.SetEnterBuilding (Database::EMPTY_ID);
  StopCharacter (c);
  StopMining (c);
}

void
ProcessEnterBuildings (Database& db, DynObstacles& dyn, const Context& ctx)
{
  BuildingsTable buildings(db);
  CharacterTable characters(db);
  auto res = characters.QueryForEnterBuilding ();

  unsigned processed = 0;
  unsigned entered = 0;
  while (res.Step ())
    {
      ++processed;
      auto c = characters.GetFromResult (res);

      if (c->IsBusy ())
        {
          LOG (WARNING)
              << "Busy character " << c->GetId () << " can't enter building";
          continue;
        }

      const auto buildingId = c->GetEnterBuilding ();
      CHECK_NE (buildingId, Database::EMPTY_ID);

      auto b = buildings.GetById (buildingId);

      /* The building might have been destroyed in the mean time.  In this case
         we just cancel the intent.  */
      if (b == nullptr)
        {
          LOG (WARNING)
              << "Character " << c->GetId ()
              << " wants to enter non-existing building " << buildingId;
          c->SetEnterBuilding (Database::EMPTY_ID);
          continue;
        }

      HexCoord centre;
      unsigned radius;
      GetGateway (*b, ctx, centre, radius);
      const unsigned dist = HexCoord::DistanceL1 (c->GetPosition (), centre);
      if (dist > radius)
        {
          /* This is probably the most common case, no log spam here.  */
          continue;
        }

      LOG (INFO)
          << "Character " << c->GetId () << " is entering " << buildingId;
      ++entered;
      EnterBuilding (*c, *b, dyn);
    }

  LOG (INFO)
      << "Processed " << processed
      << " characters with 'enter building' intent, "
      << entered << " were able to enter";
}

void
LeaveBuilding (BuildingsTable& buildings, Character& c,
               xaya::Random& rnd, DynObstacles& dyn, const Context& ctx)
{
  CHECK (c.IsInBuilding ());
  auto b = buildings.GetById (c.GetBuildingId ());
  CHECK (b != nullptr);

  HexCoord centre;
  unsigned radius;
  GetGateway (*b, ctx, centre, radius);
  const auto pos = ChooseSpawnLocation (centre, radius, rnd, dyn, ctx);

  LOG (INFO)
      << "Character " << c.GetId ()
      << " is leaving building " << b->GetId ()
      << " to location " << pos;
  c.SetPosition (pos);
  dyn.AddVehicle (pos);
}

bool
LeaveBuildingTo (BuildingsTable& buildings, Character& c,
                 const HexCoord& pos,
                 DynObstacles& dyn, const Context& ctx)
{
  CHECK (c.IsInBuilding ());
  auto b = buildings.GetById (c.GetBuildingId ());
  CHECK (b != nullptr);

  /* The position is checked only now and not already when parsing the move,
     since whether or not it is free depends on other moves and vehicles.
     If it can't be used, we do not fall back to a random location.  The
     player may have planned for the chosen location (e.g. sent waypoints
     starting from there), so it is better to just stay inside.  */
  const auto radius = ctx.RoConfig ().Building (b->GetType ()).enter_radius ();
  const unsigned dist = HexCoord::DistanceL1 (pos, b->GetCentre ());
  if (dist > radius
        || !ctx.Map ().IsOnMap (pos) || !ctx.Map ().IsPassable (pos)
        || !dyn.IsFree (pos))
    {
      LOG (WARNING)
          << "Character " << c.GetId ()
          << " can't leave building " << b->GetId ()
          << " to location " << pos;
      return false;
    }

  /* Starter zones of other factions are obstacles for movement, so we
     also do not allow characters to exit into them.  */
  const Faction starter = ctx.Map ().SafeZones ().StarterFor (pos);
  if (starter != Faction::INVALID && starter != c.GetFaction ())
    {
      LOG (WARNING)
          << "Character " << c.GetId ()
          << " can't leave building " << b->GetId ()
          << " to location " << pos << " in another faction's starter zone";
      return false;
    }

  LOG (INFO)
      << "Character " << c.GetId ()
      << " is leaving building " << b->GetId ()
      << " to chosen location " << pos;
  c.SetPosition (pos);
  dyn.AddVehicle (pos);

  return true;
}

} // namespace pxd
