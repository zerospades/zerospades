/*
 Copyright (c) 2013 yvt

 This file is part of OpenSpades.

 OpenSpades is free software: you can redistribute it and/or modify
 it under the terms of the GNU General Public License as published by
 the Free Software Foundation, either version 3 of the License, or
 (at your option) any later version.

 OpenSpades is distributed in the hope that it will be useful,
 but WITHOUT ANY WARRANTY; without even the implied warranty of
 MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 GNU General Public License for more details.

 You should have received a copy of the GNU General Public License
 along with OpenSpades.	 If not, see <http://www.gnu.org/licenses/>.

 */

#pragma once

#include <string>
#include <vector>

#include <Core/Math.h>

namespace spades {
	namespace client {
		class IRenderer;
		class GameMap;
		class Player;
		class IModel;

		class Corpse {
			enum NodeType {
				// torso in CW seen from front
				Torso1,
				Torso2,
				Torso3,
				Torso4,
				Arm1, // Torso1
				Arm2, // Torso2
				Leg1, // Torso3
				Leg2, // Torso4
				Head,
				NodeCount
			};

			struct Node {
				Vector3 pos;
				Vector3 prev;
				float radius;
				float invMass;
			};

			struct Constraint {
				NodeType a, b;
				float rest;
				float stiffness;
				// Only pushes the nodes apart when they are closer than `rest`.
				bool minOnly;
			};

			IRenderer& renderer;
			GameMap& map;
			int playerId;
			Vector3 color;
			std::string weaponName;
			bool isLocalPlayer;
			bool isZombiePlayer;
			bool isChristmasOn;

			Node nodes[NodeCount];
			std::vector<Constraint> constraints;

			/** Time that has not been simulated yet. */
			float timeAccum;

			/**
			 * Extra rotation of the head around the neck (rotation vector, world
			 * space) and its angular velocity. It makes the head snap when hit.
			 */
			Vector3 headSpin;
			Vector3 headSpinVel;

			void SetNode(NodeType n, Vector3);
			void SetNode(NodeType n, Vector4);

			void AddBone(NodeType a, NodeType b);
			void AddLimit(NodeType a, NodeType b, float minDistance);
			void AddVelocity(NodeType n, const Vector3& v);

			void SolveDistance(const Constraint& c);
			void SolveNeck();
			void SolveConstraints();

			void CollideNode(Node& n);
			void CollideEdge(const Constraint& c);

			/** Advance one fixed step. `worldTime` is the shared clock at the start of the step. */
			void Step(float worldTime);

		public:
			/**
			 * Construct a "corpse" client object.
			 *
			 * @param renderer The renderer. Must outlive `Corpse`.
			 * @param map The game map, used for physics. Must outlive `Corpse`.
			 * @param p The player to create a corpse from. Can be destroyed
			 *			after `Corpse` is constructed.
			 */
			Corpse(IRenderer& renderer, GameMap& map, Player& p, bool isChristmasOn);
			~Corpse();

			/**
			 * Advance the simulation.
			 *
			 * @param dt The time to simulate.
			 * @param worldTime A clock shared by all corpses.
			 */
			void Update(float dt, float worldTime);

			int GetPlayerId() { return playerId; }

			void AddToScene();

			Vector3 GetCenter();
			bool IsVisibleFrom(Vector3 eye);

			/**
			 * Hit the head with the velocity `v`. The shoulders are dragged along.
			 * `spin` scales how hard the head snaps around the neck (0 for none,
			 * 1 for a headshot).
			 */
			void AddHeadImpulse(const Vector3&, float spin = 0.0F);
			void AddImpulse(const Vector3&);
		};
	} // namespace client
} // namespace spades