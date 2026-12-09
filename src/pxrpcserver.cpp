/*
    GSP for the Taurion blockchain game
    Copyright (C) 2019-2026  Autonomous Worlds Ltd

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

#include "pxrpcserver.hpp"

#include "config.h"

#include "buildings.hpp"
#include "jsonutils.hpp"
#include "movement.hpp"
#include "services.hpp"
#include "version.hpp"

#include "database/itemcounts.hpp"
#include "database/roconfig.hpp"
#include "proto/roconfig.hpp"

#include <xayagame/gamerpcserver.hpp>

#include <glog/logging.h>

#include <algorithm>
#include <limits>
#include <sstream>
#include <string>

namespace pxd
{

/* ************************************************************************** */

namespace
{

/**
 * Maximum number of past blocks for which getregions can be called.  This is
 * about three days of Polygon blocks (at around 1.5 seconds per block).
 */
constexpr int MAX_REGIONS_HEIGHT_DIFFERENCE = 40 * 60 * 24 * 3;

/**
 * Maximum l1range accepted for findpath.  A search with range l needs about
 * 8 * (2l + 1)^2 bytes, i.e. 5 GB at the cap, and parallel calls each need
 * that much; the RPC interface is meant for the operator's own use.
 * The value is still larger than the L1 distance between any two tiles
 * on the map (about 12.3k), so it does not restrict which paths can be found.
 */
constexpr int MAX_FINDPATH_L1RANGE = 12'500;

/**
 * Error codes returned from the PX RPC server.  All values should have an
 * explicit integer number, because this also defines the RPC protocol
 * itself for clients that do not have access to the ErrorCode enum
 * directly and only read the integer values.
 */
enum class ErrorCode
{

  /* Invalid values for arguments (e.g. passing a malformed JSON value for
     a HexCoord or an out-of-range integer.  */
  INVALID_ARGUMENT = -1,

  /* Non-existing or uninitialised account passed as associated name
     for some RPC.  */
  INVALID_ACCOUNT = -2,

  /* Specific errors with findpath.  */
  FINDPATH_NO_CONNECTION = 1,
  FINDPATH_ENCODE_FAILED = 4,

  /* Specific errors with getregionat.  */
  REGIONAT_OUT_OF_MAP = 2,

  /* Specific errors with getregions.  */
  GETREGIONS_FROM_TOO_LOW = 3,

};

/**
 * Throws a JSON-RPC error from the current method.  This throws an exception,
 * so does not return to the caller in a normal way.
 */
void
ReturnError (const ErrorCode code, const std::string& msg)
{
  throw jsonrpc::JsonRpcException (static_cast<int> (code), msg);
}

/**
 * Checks that a given integer is within the given bounds.  Otherwise
 * returns an INVALID_ARGUMENT error.  Both bounds are inclusive.
 */
void
CheckIntBounds (const std::string& name, const int value,
                const int min, const int max)
{
  if (value >= min && value <= max)
    return;

  std::ostringstream msg;
  msg << name << " is out of bounds (" << value << " is not within "
      << min << " and " << max << ")";
  ReturnError (ErrorCode::INVALID_ARGUMENT, msg.str ());
}

} // anonymous namespace

/* ************************************************************************** */

NonStateRpcServer::NonStateRpcServer (jsonrpc::AbstractServerConnector& conn,
                                      const BaseMap& m, const xaya::Chain c)
  : NonStateRpcServerStub(conn), map(m)
{
  /* There are no buildings yet, so the config does not matter.  */
  std::lock_guard<std::mutex> lock(mutDynObstacles);
  dyn = std::make_shared<PathingData> (RoConfig (c));
}

bool
NonStateRpcServer::AddBuildingsFromJson (const RoConfig& cfg,
                                         const Json::Value& buildings,
                                         PathingData& dyn) const
{
  /* This is enforced already by libjson-rpc-cpp's stub generator.  */
  CHECK (buildings.isArray ());

  for (const auto& b : buildings)
    {
      if (!b.isObject ())
        return false;

      Database::IdT id;
      if (!IdFromJson (b["id"], id))
        return false;

      const auto& typeVal = b["type"];
      if (!typeVal.isString ())
        return false;
      const std::string type = typeVal.asString ();
      if (cfg.BuildingOrNull (type) == nullptr)
        return false;

      const auto& rotVal = b["rotationsteps"];
      if (!rotVal.isInt64 ())
        return false;
      const int rot = rotVal.asInt64 ();
      if (rot < 0 || rot > 5)
        return false;
      proto::ShapeTransformation trafo;
      trafo.set_rotation_steps (rot);

      HexCoord centre;
      if (!CoordFromJson (b["centre"], centre))
        return false;

      /* The dynamic obstacles can only hold tiles on the map.  */
      for (const auto& tile : GetBuildingShape (type, trafo, centre, cfg))
        if (!map.IsOnMap (tile))
          return false;

      std::vector<HexCoord> shape;
      if (!dyn.obstacles.AddBuilding (type, trafo, centre, shape))
        {
          LOG (WARNING) << "Adding the building failed\n" << b;
          return false;
        }

      for (const auto& tile : shape)
        CHECK (dyn.buildingIds.emplace (tile, id).second);
    }

  return true;
}

bool
NonStateRpcServer::AddCharactersFromJson (const Json::Value& characters,
                                          PathingData& dyn) const
{
  /* This is enforced already by libjson-rpc-cpp's stub generator.  */
  CHECK (characters.isArray ());

  for (const auto& c : characters)
    {
      if (!c.isObject ())
        return false;

      /* If the character is in a building, we just ignore them rather than
         failing for missing "position".  */
      if (c.isMember ("inbuilding"))
        continue;

      HexCoord pos;
      if (!CoordFromJson (c["position"], pos) || !map.IsOnMap (pos))
        return false;

      dyn.obstacles.AddVehicle (pos);
    }

  return true;
}

void
NonStateRpcServer::SetPathData (const RoConfig& cfg,
                                const Json::Value& buildings,
                                const Json::Value& characters)
{
  /* We first construct the full obstacle map, and only lock the mutex
     later on when replacing the pointer in the instance.  This avoids
     locking for a longer time while processing the buildings.  */

  auto fresh = std::make_shared<PathingData> (cfg);
  if (!AddBuildingsFromJson (cfg, buildings, *fresh))
    ReturnError (ErrorCode::INVALID_ARGUMENT, "buildings is invalid");
  if (!AddCharactersFromJson (characters, *fresh))
    ReturnError (ErrorCode::INVALID_ARGUMENT, "characters is invalid");

  {
    std::lock_guard<std::mutex> lock(mutDynObstacles);
    dyn = std::move (fresh);
  }
}

Json::Value
NonStateRpcServer::findpath (const Json::Value& exbuildings,
                             const std::string& faction,
                             const int l1range,
                             const Json::Value& source,
                             const Json::Value& target)
{
  LOG (INFO)
      << "RPC method called: findpath\n"
      << "  l1range=" << l1range << ", faction=" << faction << "\n"
      << "  source=" << source << ",\n"
      << "  target=" << target << ",\n"
      << "  exbuildings=" << exbuildings;

  HexCoord sourceCoord;
  if (!CoordFromJson (source, sourceCoord))
    ReturnError (ErrorCode::INVALID_ARGUMENT,
                 "source is not a valid coordinate");

  HexCoord targetCoord;
  if (!CoordFromJson (target, targetCoord))
    ReturnError (ErrorCode::INVALID_ARGUMENT,
                 "target is not a valid coordinate");

  const Faction f = FactionFromString (faction);
  switch (f)
    {
    case Faction::INVALID:
    case Faction::ANCIENT:
      ReturnError (ErrorCode::INVALID_ARGUMENT, "faction is invalid");

    case Faction::RED:
    case Faction::GREEN:
    case Faction::BLUE:
      break;

    default:
      LOG (FATAL) << "Unexpected faction: " << static_cast<int> (f);
      break;
    }

  CheckIntBounds ("l1range", l1range, 0, MAX_FINDPATH_L1RANGE);

  std::unordered_set<Database::IdT> exBuildingIds;
  CHECK (exbuildings.isArray ());
  for (const auto& entry : exbuildings)
    {
      Database::IdT id;
      if (!IdFromJson (entry, id))
        ReturnError (ErrorCode::INVALID_ARGUMENT, "exbuildings is not valid");
      exBuildingIds.insert (id);
    }

  /* We do not want to keep a lock on the dyn mutex while the potentially
     long call is running.  Instead, we just copy the shared pointer and
     then release the lock again.  Once created, the DynObstacle instance
     (inside the shared pointer) is immutable, so this is safe.  */
  std::shared_ptr<const PathingData> dynCopy;
  {
    std::lock_guard<std::mutex> lock(mutDynObstacles);
    dynCopy = dyn;
  }
  CHECK (dynCopy != nullptr);

  PathFinder finder(targetCoord);
  const auto edges = [&] (const HexCoord& from, const HexCoord& to)
    {
      auto base = MovementEdgeWeight (map, f, from, to);
      if (base == PathFinder::NO_CONNECTION)
        return PathFinder::NO_CONNECTION;

      /* If the path is blocked by a building, look closer to see if it is one
         of the buildings we want to ignore or not.  */
      if (dynCopy->obstacles.IsBuilding (to))
        {
          const auto mitTiles = dynCopy->buildingIds.find (to);
          if (mitTiles == dynCopy->buildingIds.end ()
                || exBuildingIds.count (mitTiles->second) == 0)
            return PathFinder::NO_CONNECTION;
        }

      if (dynCopy->obstacles.HasVehicle (to))
        base *= MULTI_VEHICLE_SLOWDOWN;

      return base;
    };

  /* A tile off the map is connected to nothing.  There must not even be
     a search for it, as the distance between two coordinates that are not
     both on the map may overflow HexCoord::IntT.  */
  PathFinder::DistanceT dist = PathFinder::NO_CONNECTION;
  if (map.IsOnMap (sourceCoord) && map.IsOnMap (targetCoord))
    dist = finder.Compute (edges, sourceCoord, l1range);

  if (dist == PathFinder::NO_CONNECTION)
    ReturnError (ErrorCode::FINDPATH_NO_CONNECTION,
                 "no connection between source and target"
                 " within the given l1range");

  /* Now step the path and construct waypoints, so that it is a principal
     direction between each of them.  */
  std::vector<HexCoord> wp;
  PathFinder::Stepper path = finder.StepPath (sourceCoord);
  wp.push_back (path.GetPosition ());
  HexCoord prev = wp.back ();
  while (path.HasMore ())
    {
      path.Next ();

      HexCoord dir;
      HexCoord::IntT steps;
      if (!wp.back ().IsPrincipalDirectionTo (path.GetPosition (), dir, steps))
        wp.push_back (prev);

      prev = path.GetPosition ();
    }
  if (wp.back () != path.GetPosition ())
    wp.push_back (path.GetPosition ());

  Json::Value jsonWp;
  std::string encoded;
  if (!EncodeWaypoints (wp, jsonWp, encoded))
    ReturnError (ErrorCode::FINDPATH_ENCODE_FAILED,
                 "could not encode waypoints");

  Json::Value res(Json::objectValue);
  res["dist"] = dist;
  res["wp"] = jsonWp;
  res["encoded"] = encoded;

  return res;
}

std::string
NonStateRpcServer::encodewaypoints (const Json::Value& wp)
{
  LOG (INFO) << "RPC method called: encodewaypoints\n" << wp;

  CHECK (wp.isArray ());

  std::vector<HexCoord> wpArr;
  for (const auto& entry : wp)
    {
      HexCoord c;
      if (!CoordFromJson (entry, c))
        ReturnError (ErrorCode::INVALID_ARGUMENT, "invalid waypoints");
      wpArr.push_back (c);
    }

  Json::Value jsonWp;
  std::string encoded;
  if (!EncodeWaypoints (wpArr, jsonWp, encoded))
    ReturnError (ErrorCode::FINDPATH_ENCODE_FAILED,
                 "could not encode waypoints");

  return encoded;
}

Json::Value
NonStateRpcServer::getregionat (const Json::Value& coord)
{
  LOG (INFO)
      << "RPC method called: getregionat\n"
      << "  coord=" << coord;

  HexCoord c;
  if (!CoordFromJson (coord, c))
    ReturnError (ErrorCode::INVALID_ARGUMENT,
                 "coord is not a valid coordinate");

  if (!map.IsOnMap (c))
    ReturnError (ErrorCode::REGIONAT_OUT_OF_MAP,
                 "coord is outside the game map");

  RegionMap::IdT id;
  const auto tiles = map.Regions ().GetRegionShape (c, id);

  Json::Value tilesArr(Json::arrayValue);
  for (const auto& c : tiles)
    tilesArr.append (CoordToJson (c));

  Json::Value res(Json::objectValue);
  res["id"] = id;
  res["tiles"] = tilesArr;

  return res;
}

Json::Value
NonStateRpcServer::getversion ()
{
  LOG (INFO) << "RPC method called: getversion";

  Json::Value res(Json::objectValue);
  res["package"] = PACKAGE_VERSION;
  res["git"] = GIT_VERSION;

  return res;
}

/* ************************************************************************** */

void
PXRpcServer::stop ()
{
  LOG (INFO) << "RPC method called: stop";
  game.RequestStop ();
}

Json::Value
PXRpcServer::getcurrentstate ()
{
  LOG (INFO) << "RPC method called: getcurrentstate";
  return game.GetCurrentJsonState ();
}

Json::Value
PXRpcServer::getnullstate ()
{
  LOG (INFO) << "RPC method called: getnullstate";
  return game.GetNullJsonState ();
}

Json::Value
PXRpcServer::getpendingstate ()
{
  LOG (INFO) << "RPC method called: getpendingstate";
  return game.GetPendingJsonState ();
}

Json::Value
PXRpcServer::waitforpendingchange (const int oldVersion)
{
  LOG (INFO) << "RPC method called: waitforpendingchange " << oldVersion;
  return game.WaitForPendingChange (oldVersion);
}

std::string
PXRpcServer::waitforchange (const std::string& knownBlock)
{
  LOG (INFO) << "RPC method called: waitforchange " << knownBlock;
  return xaya::GameRpcServer::DefaultWaitForChange (game, knownBlock);
}

Json::Value
PXRpcServer::getaccounts ()
{
  LOG (INFO) << "RPC method called: getaccounts";
  return logic.GetCustomStateData (game,
    [] (GameStateJson& gsj)
      {
        return gsj.Accounts ();
      });
}

Json::Value
PXRpcServer::getbuildings ()
{
  LOG (INFO) << "RPC method called: getbuildings";
  return logic.GetCustomStateData (game,
    [] (GameStateJson& gsj)
      {
        return gsj.Buildings ();
      });
}

Json::Value
PXRpcServer::getbuildingshape (const Json::Value& centre, const int rot,
                               const std::string& type)
{
  LOG (INFO)
      << "RPC method called: getbuildingshape " << type << "\n"
      << "  centre=" << centre << "\n"
      << "  rot=" << rot;

  HexCoord c;
  if (!CoordFromJson (centre, c))
    ReturnError (ErrorCode::INVALID_ARGUMENT,
                 "centre is not a valid coordinate");

  if (rot < 0 || rot >= 6)
    ReturnError (ErrorCode::INVALID_ARGUMENT,
                 "rot is outside the valid range [0, 5]");

  /* The shape comes from the building data in the roconfig, which admin
     commands can modify at runtime, so this is a state read.  */
  return logic.GetCustomStateData (game,
    [this, &c, rot, &type] (Database& db, const xaya::uint256& hash,
                            const unsigned height)
      {
        const RoConfig cfg = RoConfigStorage (db).Load (logic.GetChain ());
        if (cfg.BuildingOrNull (type) == nullptr)
          ReturnError (ErrorCode::INVALID_ARGUMENT, "unknown building type");

        proto::ShapeTransformation trafo;
        trafo.set_rotation_steps (rot);

        Json::Value res(Json::arrayValue);
        for (const auto& t : GetBuildingShape (type, trafo, c, cfg))
          res.append (CoordToJson (t));

        return res;
      });
}

Json::Value
PXRpcServer::getjobs ()
{
  LOG (INFO) << "RPC method called: getjobs";
  return logic.GetCustomStateData (game,
    [] (GameStateJson& gsj)
      {
        return gsj.Jobs ();
      });
}

Json::Value
PXRpcServer::getjobsparams ()
{
  LOG (INFO) << "RPC method called: getjobsparams";
  return logic.GetCustomStateData (game,
    [] (GameStateJson& gsj)
      {
        return gsj.JobsParams ();
      });
}

Json::Value
PXRpcServer::getcharacters ()
{
  LOG (INFO) << "RPC method called: getcharacters";
  return logic.GetCustomStateData (game,
    [] (GameStateJson& gsj)
      {
        return gsj.Characters ();
      });
}

Json::Value
PXRpcServer::getgroundloot ()
{
  LOG (INFO) << "RPC method called: getgroundloot";
  return logic.GetCustomStateData (game,
    [] (GameStateJson& gsj)
      {
        return gsj.GroundLoot ();
      });
}

Json::Value
PXRpcServer::getongoings ()
{
  LOG (INFO) << "RPC method called: getongoings";
  return logic.GetCustomStateData (game,
    [] (GameStateJson& gsj)
      {
        return gsj.OngoingOperations ();
      });
}

Json::Value
PXRpcServer::getregions (const int fromHeight)
{
  LOG (INFO) << "RPC method called: getregions " << fromHeight;

  return logic.GetCustomStateData (game,
    [fromHeight] (GameStateJson& gsj, const xaya::uint256 hash,
                  const int height)
      {
        const int minHeight = height - MAX_REGIONS_HEIGHT_DIFFERENCE;
        if (fromHeight < minHeight)
          {
            std::ostringstream msg;
            msg << "fromHeight " << fromHeight
                << " is too low for current block height " << height
                << ", needs to be at least " << minHeight;
            ReturnError (ErrorCode::GETREGIONS_FROM_TOO_LOW, msg.str ());
          }

        return gsj.Regions (std::max (fromHeight, 0));
      });
}

Json::Value
PXRpcServer::getmoneysupply ()
{
  LOG (INFO) << "RPC method called: getmoneysupply";
  return logic.GetCustomStateData (game,
    [] (GameStateJson& gsj)
      {
        return gsj.MoneySupply ();
      });
}

Json::Value
PXRpcServer::getprizestats ()
{
  LOG (INFO) << "RPC method called: getprizestats";
  return logic.GetCustomStateData (game,
    [] (GameStateJson& gsj)
      {
        return gsj.PrizeStats ();
      });
}

Json::Value
PXRpcServer::gettradehistory (const int building, const std::string& item)
{
  LOG (INFO)
      << "RPC method called: gettradehistory "
      << item << " " << building;

  /* A negative value is not a valid ID to bind in the query.  */
  CheckIntBounds ("building", building, 0, std::numeric_limits<int>::max ());

  return logic.GetCustomStateData (game,
    [building, &item] (GameStateJson& gsj)
      {
        return gsj.TradeHistory (item, building);
      });
}

Json::Value
PXRpcServer::getbootstrapdata ()
{
  LOG (INFO) << "RPC method called: getbootstrapdata";
  return logic.GetCustomStateData (game,
    [] (GameStateJson& gsj)
      {
        return gsj.BootstrapData ();
      });
}

Json::Value
PXRpcServer::getchanges (const std::string& fromBlock)
{
  LOG (INFO) << "RPC method called: getchanges " << fromBlock;

  xaya::uint256 block;
  if (!block.FromHex (fromBlock))
    ReturnError (ErrorCode::INVALID_ARGUMENT,
                 "invalid block hash: " + fromBlock);

  return logic.GetCustomStateData (game,
    [&block] (GameStateJson& gsj, const xaya::uint256& hash,
              const unsigned height)
      {
        return gsj.Changes (block, height);
      });
}

Json::Value
PXRpcServer::getserviceinfo (const std::string& name, const Json::Value& op)
{
  LOG (INFO) << "RPC method called: getserviceinfo " << name << "\n" << op;
  return logic.GetCustomStateData (game,
    [&] (Database& db, const xaya::uint256& hash, const unsigned height)
    {
      unsigned sbHeight = 0;
      int64_t sbTimestamp;
      if (db.LastSuperBlock (sbHeight, sbTimestamp))
        sbHeight += 1;

      const Context ctx(db, logic.GetChain (), logic.GetBaseMap (),
                        sbHeight, height + 1, Context::NO_TIMESTAMP);

      AccountsTable accounts(db);
      BuildingsTable buildings(db);
      BuildingInventoriesTable inv(db);
      CharacterTable characters(db);
      ItemCounts cnt(db);
      OngoingsTable ong(db);

      /* Service operations are only defined for accounts that have chosen
         a faction, as they are only processed for those.  */
      const auto acc = accounts.GetByName (name);
      if (acc == nullptr || !acc->IsInitialised ())
        {
          std::ostringstream msg;
          msg << "account does not exist or is not initialised: " << name;
          ReturnError (ErrorCode::INVALID_ACCOUNT, msg.str ());
        }

      const auto parsed = ServiceOperation::Parse (*acc, op, ctx,
                                                   accounts, buildings, inv,
                                                   characters, cnt, ong);
      if (parsed == nullptr)
        return Json::Value ();

      /* The details are only defined for an operation that is valid by
         itself (e.g. names a known item and an existing character).  */
      Json::Value res(Json::objectValue);
      if (parsed->IsValid ())
        res = parsed->ToPendingJson ();
      res["valid"] = parsed->IsFullyValid ();

      return res;
    });
}

bool
PXRpcServer::setpathdata (const Json::Value& buildings,
                          const Json::Value& characters)
{
  LOG (INFO) << "RPC method called: setpathdata";
  VLOG (1) << "  Buildings data:\n" << buildings;
  VLOG (1) << "  Character data:\n" << characters;

  /* The building shapes come from the roconfig as of the game state, which
     is the compiled-in one as long as there is no state yet.  */
  RoConfig cfg(logic.GetChain ());
  logic.GetCustomStateData (game,
    [this, &cfg] (Database& db, const xaya::uint256& hash,
                  const unsigned height)
      {
        cfg = RoConfigStorage (db).Load (logic.GetChain ());
        return Json::Value ();
      });
  nonstate.SetPathData (cfg, buildings, characters);

  /* The return value does not really mean anything.  But we can't nicely
     tell libjson-rpc-cpp that the method returns null, and we can't make it
     into a notification either, as the caller might want feedback on when
     processing is done.  */
  return true;
}

/* ************************************************************************** */

} // namespace pxd
