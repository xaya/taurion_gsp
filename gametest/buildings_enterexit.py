#!/usr/bin/env python3

#   GSP for the Taurion blockchain game
#   Copyright (C) 2019-2025  Autonomous Worlds Ltd
#
#   This program is free software: you can redistribute it and/or modify
#   it under the terms of the GNU General Public License as published by
#   the Free Software Foundation, either version 3 of the License, or
#   (at your option) any later version.
#
#   This program is distributed in the hope that it will be useful,
#   but WITHOUT ANY WARRANTY; without even the implied warranty of
#   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
#   GNU General Public License for more details.
#
#   You should have received a copy of the GNU General Public License
#   along with this program.  If not, see <https://www.gnu.org/licenses/>.

"""
Tests entering and exiting buildings with characters.
"""

from pxtest import PXTest


def l1Distance (a, b):
  dx = a["x"] - b["x"]
  dy = a["y"] - b["y"]
  return max (abs (dx), abs (dy), abs (dx + dy))


class BuildingsEnterExitTest (PXTest):

  def run (self):
    self.mainLogger.info ("Placing a building...")
    self.build ("checkmark", None, {"x": 0, "y": 0}, rot=0)
    building = 1001
    self.assertEqual (self.getBuildings ()[building].getType (), "checkmark")

    self.mainLogger.info ("Entering building with character...")
    self.initAccount ("domob", "r")
    self.createCharacters ("domob")
    self.generate (1)
    self.changeCharacterVehicle ("domob", "light attacker")
    self.moveCharactersTo ({"domob": {"x": 20, "y": 0}})
    c = self.getCharacters ()["domob"]
    c.sendMove ({
      "wp": c.findPath ({"x": 3, "y": 0}),
      "eb": building
    })
    self.generate (2)
    self.snapshot = self.env.snapshot ()

    c = self.getCharacters ()["domob"]
    self.assertEqual (c.isInBuilding (), False)
    self.assertEqual (c.data["enterbuilding"], building)

    self.generate (10)
    c = self.getCharacters ()["domob"]
    self.assertEqual (c.isInBuilding (), True)
    self.assertEqual (c.getBuildingId (), building)

    self.mainLogger.info ("Exiting building...")
    self.getCharacters ()["domob"].sendMove ({"xb": {}})
    self.generate (1)
    self.assertEqual (self.getCharacters ()["domob"].isInBuilding (), False)

    self.mainLogger.info ("Exiting building to a chosen position...")
    self.getCharacters ()["domob"].sendMove ({"eb": building})
    self.generate (1)
    self.assertEqual (self.getCharacters ()["domob"].isInBuilding (), True)
    self.getCharacters ()["domob"].sendMove ({
      "xb": {"pos": {"x": 3, "y": 0}},
      "wp": self.rpc.game.encodewaypoints (wp=[{"x": 6, "y": 0}]),
    })
    self.generate (5)
    c = self.getCharacters ()["domob"]
    self.assertEqual (c.isInBuilding (), False)
    self.assertEqual (c.getPosition (), {"x": 6, "y": 0})

    self.mainLogger.info ("Attacking and being inside buildings...")
    self.initAccount ("andy", "g")
    self.createCharacters ("andy")
    self.generate (1)
    self.changeCharacterVehicle ("andy", "light attacker")
    self.moveCharactersTo ({
      "domob": {"x": 5, "y": 0},
      "andy": {"x": 5, "y": 0},
    })

    chars = self.getCharacters ()
    self.assertEqual (chars["andy"].getTargets ()[0]["id"],
                      chars["domob"].getId ())
    self.assertEqual (chars["domob"].getTargets ()[0]["id"],
                      chars["andy"].getId ())

    chars["andy"].sendMove ({"eb": building})
    self.generate (1)
    chars = self.getCharacters ()
    self.assertEqual (chars["andy"].isInBuilding (), True)
    self.assertEqual (chars["andy"].getTargets (), [])
    self.assertEqual (chars["domob"].getTargets (), [])

    self.testStationGateway ()
    self.testReorg ()

  def testStationGateway (self):
    self.mainLogger.info ("Docking at a station through its gateway...")
    self.initAccount ("newbie", "r")
    self.createCharacters ("newbie")
    self.generate (1)
    station = self.getCharacters ()["newbie"].getBuildingId ()
    gateway = self.getBuildings ()[station].data["gateway"]

    self.getCharacters ()["newbie"].sendMove ({"xb": {}})
    self.generate (1)
    c = self.getCharacters ()["newbie"]
    self.assertEqual (c.isInBuilding (), False)
    assert l1Distance (c.getPosition (), gateway["centre"]) <= gateway["radius"]

    # This is within the station's enter radius, but not its gateway.
    outside = {"x": gateway["centre"]["x"] + 20, "y": gateway["centre"]["y"]}
    self.moveCharactersTo ({"newbie": outside})
    self.getCharacters ()["newbie"].sendMove ({"eb": station})
    self.generate (1)
    c = self.getCharacters ()["newbie"]
    self.assertEqual (c.isInBuilding (), False)
    self.assertEqual (c.data["enterbuilding"], station)

    # The intent to enter is still set, so the character enters once it
    # has moved into the gateway.
    c.sendMove ({"wp": c.findPath (gateway["centre"])})
    self.generate (20)
    self.assertEqual (self.getCharacters ()["newbie"].getBuildingId (), station)

  def testReorg (self):
    self.mainLogger.info ("Testing reorg...")

    self.snapshot.restore ()

    self.getCharacters ()["domob"].sendMove ({"eb": None})
    self.generate (20)
    c = self.getCharacters ()["domob"]
    self.assertEqual (c.isInBuilding (), False)
    self.assertEqual (c.getPosition (), {"x": 3, "y": 0})
    assert "enterbuilding" not in c.data
    

if __name__ == "__main__":
  BuildingsEnterExitTest ().main ()
