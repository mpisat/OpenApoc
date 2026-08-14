#include "framework/configfile.h"
#include "framework/filesystem.h"
#include "framework/framework.h"
#include "framework/logger.h"
#include "game/state/battle/battle.h"
#include "game/state/battle/battleitem.h"
#include "game/state/battle/battleunit.h"
#include "game/state/battle/battleunitmission.h"
#include "game/state/city/base.h"
#include "game/state/city/building.h"
#include "game/state/city/city.h"
#include "game/state/city/facility.h"
#include "game/state/city/research.h"
#include "game/state/city/vehicle.h"
#include "game/state/city/vehiclemission.h"
#include "game/state/gamestate.h"
#include "game/state/gamestate_serialize.h"
#include "game/state/rules/battle/battlemapparttype.h"
#include "game/state/rules/battle/battlemaptileset.h"
#include "game/state/shared/agent.h"
#include "game/state/shared/aequipment.h"
#include "game/state/shared/doodad.h"
#include "game/state/tilemap/tilemap.h"
#include "game/ui/base/researchscreen.h"
#include "library/strings.h"
#include <algorithm>
#include <iostream>
#include <sstream>
#include <thread>

// Find a scientist agent owned by the player
static OpenApoc::StateRef<OpenApoc::Agent> findScientist(OpenApoc::sp<OpenApoc::GameState> state,
                                                         OpenApoc::AgentType::Role role)
{
	for (auto &agent : state->agents)
	{
		if (agent.second->owner == state->getPlayer() && agent.second->type->role == role &&
		    !agent.second->isAssignedToLab())
		{
			return {state.get(), agent.first};
		}
	}
	LogWarning("No scientist found");
	return {};
}

// Find a lab of the specified type in the player's bases
static OpenApoc::StateRef<OpenApoc::Lab> findLab(OpenApoc::sp<OpenApoc::GameState> state,
                                                 OpenApoc::ResearchTopic::Type type)
{
	for (auto &base : state->player_bases)
	{
		for (auto &facility : base.second->facilities)
		{
			if (facility->lab && facility->lab->type == type)
			{
				return {state.get(), facility->lab};
			}
		}
	}
	LogWarning("No lab found");
	return {};
}

// Create a second base for the player if one doesn't exist
// Returns the building of the second base
static OpenApoc::StateRef<OpenApoc::Building>
ensureSecondBase(OpenApoc::sp<OpenApoc::GameState> state)
{
	if (state->player_bases.size() >= 2)
	{
		// Return the building of any base that isn't the current one
		for (auto &base : state->player_bases)
		{
			if (base.second->building != state->current_base->building)
			{
				return base.second->building;
			}
		}
	}

	// Create a random new second base
	OpenApoc::sp<OpenApoc::Building> targetBuilding;
	for (auto &b : state->current_city->buildings)
	{
		// Building must have a base layout and not already have a base
		if (b->base_layout && !b->base && !b->initialInfiltration)
		{
			targetBuilding = b.getSp();
			break;
		}
	}

	if (!targetBuilding)
	{
		LogWarning("No eligible building found for second base");
		return {};
	}

	// Create the new base
	OpenApoc::StateRef<OpenApoc::Building> buildingRef{state.get(), targetBuilding};
	auto base = OpenApoc::mksp<OpenApoc::Base>(*state, buildingRef);
	// Init it with the starting layout to ensure we have the required facilities
	base->startingBase(*state);
	base->name = "Base " + OpenApoc::Strings::fromInteger(state->player_bases.size() + 1);

	OpenApoc::UString baseId = OpenApoc::Base::getPrefix() +
	                           OpenApoc::Strings::fromInteger(state->player_bases.size() + 1);
	state->player_bases[baseId] = base;

	targetBuilding->owner = state->getPlayer();
	targetBuilding->base = {state.get(), base};

	LogInfo("Created second base '{0}' in building '{1}'", base->name, targetBuilding->name);
	return buildingRef;
}

// Test basic lab assignment and unassignment
static bool test_lab_assignment_basic(OpenApoc::sp<OpenApoc::GameState> state)
{
	LogInfo("Testing basic lab assignment...");

	auto scientist = findScientist(state, OpenApoc::AgentType::Role::BioChemist);
	if (!scientist)
	{
		LogError("No unassigned BioChemist found, skipping basic assignment test");
		return true;
	}

	auto lab = findLab(state, OpenApoc::ResearchTopic::Type::BioChem);
	if (!lab)
	{
		LogWarning("No BioChem lab found, skipping basic assignment test");
		return true;
	}

	if (scientist->isAssignedToLab())
	{
		LogError("Scientist should not be assigned to lab initially");
		return false;
	}

	scientist->lab_assigned = lab;
	lab->assigned_agents.push_back(scientist);

	if (!scientist->isAssignedToLab())
	{
		LogError("Scientist should be assigned to lab after assignment");
		return false;
	}
	if (scientist->lab_assigned != lab)
	{
		LogError("Scientist's lab_assigned should point to the lab");
		return false;
	}

	bool found = false;
	for (const auto &a : lab->assigned_agents)
	{
		if (a == scientist)
		{
			found = true;
			break;
		}
	}
	if (!found)
	{
		LogError("Scientist should be in lab's assigned_agents list");
		return false;
	}

	OpenApoc::Lab::removeAgent(lab, scientist);

	if (scientist->isAssignedToLab())
	{
		LogError("Scientist should not be assigned after removeAgent");
		return false;
	}
	if (scientist->lab_assigned != nullptr)
	{
		LogError("Scientist's lab_assigned should be nullptr after removeAgent");
		return false;
	}

	for (const auto &a : lab->assigned_agents)
	{
		if (a == scientist)
		{
			LogError("Scientist should not be in lab's assigned_agents list after removeAgent");
			return false;
		}
	}

	LogInfo("Basic lab assignment test passed");
	return true;
}

// Test that transfers agents and ensure's they're correctly removed from any assigned labs
static bool test_transfer_removes_from_lab(OpenApoc::sp<OpenApoc::GameState> state)
{
	LogInfo("Testing transfer removes from lab...");

	auto scientist = findScientist(state, OpenApoc::AgentType::Role::Physicist);
	if (!scientist)
	{
		LogError("No unassigned Physicist found, skipping transfer test");
		return true;
	}

	auto lab = findLab(state, OpenApoc::ResearchTopic::Type::Physics);
	if (!lab)
	{
		LogWarning("No Physics lab found, skipping transfer test");
		return true;
	}

	auto targetBuilding = ensureSecondBase(state);
	if (!targetBuilding)
	{
		LogError("Failed to create or find second base for transfer test");
		return false;
	}

	if (targetBuilding == scientist->homeBuilding)
	{
		LogError("Target building should be different from scientist's home building");
		return false;
	}

	scientist->lab_assigned = lab;
	lab->assigned_agents.push_back(scientist);

	if (!scientist->isAssignedToLab())
	{
		LogError("Scientist should be assigned to lab before transfer");
		return false;
	}

	size_t countBefore = lab->assigned_agents.size();

	scientist->transfer(*state, targetBuilding);

	if (scientist->isAssignedToLab())
	{
		LogError("Scientist should not be assigned to lab after transfer");
		return false;
	}
	if (scientist->lab_assigned != nullptr)
	{
		LogError("Scientist's lab_assigned should be nullptr after transfer");
		return false;
	}

	for (const auto &a : lab->assigned_agents)
	{
		if (a == scientist)
		{
			LogError("Scientist should not be in lab's assigned_agents list after transfer");
			return false;
		}
	}

	if (lab->assigned_agents.size() != countBefore - 1)
	{
		LogError("Lab's assigned_agents count should decrease by 1 after transfer");
		return false;
	}

	LogInfo("Transfer removes from lab test passed");
	return true;
}

// Test that death removes agent from any assgigned lab
static bool test_die_removes_from_lab(OpenApoc::sp<OpenApoc::GameState> state)
{
	LogInfo("Testing death removes from lab...");

	auto scientist = findScientist(state, OpenApoc::AgentType::Role::Engineer);
	if (!scientist)
	{
		LogError("No unassigned Engineer found, skipping death test");
		return true;
	}

	auto lab = findLab(state, OpenApoc::ResearchTopic::Type::Engineering);
	if (!lab)
	{
		LogWarning("No Engineering lab found, skipping death test");
		return true;
	}

	scientist->lab_assigned = lab;
	lab->assigned_agents.push_back(scientist);

	if (!scientist->isAssignedToLab())
	{
		LogError("Scientist should be assigned to lab before death");
		return false;
	}

	size_t countBefore = lab->assigned_agents.size();

	scientist->die(*state, true);

	if (scientist->lab_assigned != nullptr)
	{
		LogError("Dead scientist's lab_assigned should be nullptr");
		return false;
	}

	for (const auto &a : lab->assigned_agents)
	{
		if (a == scientist)
		{
			LogError("Dead scientist should not be in lab's assigned_agents list");
			return false;
		}
	}

	if (lab->assigned_agents.size() != countBefore - 1)
	{
		LogError("Lab's assigned_agents count should decrease by 1 after death");
		return false;
	}

	LogInfo("Death removes from lab test passed");
	return true;
}

// Test serialization roundtrip with lab assignment
static bool test_lab_assignment_serialization(OpenApoc::sp<OpenApoc::GameState> state)
{
	LogInfo("Testing lab assignment serialization...");

	auto scientist = findScientist(state, OpenApoc::AgentType::Role::BioChemist);
	if (!scientist)
	{
		LogError("No unassigned BioChemist found, skipping serialization test");
		return true;
	}

	auto lab = findLab(state, OpenApoc::ResearchTopic::Type::BioChem);
	if (!lab)
	{
		LogWarning("No BioChem lab found, skipping serialization test");
		return true;
	}

	scientist->lab_assigned = lab;
	lab->assigned_agents.push_back(scientist);

	OpenApoc::UString scientistId = scientist.id;
	OpenApoc::UString labId = lab.id;

	std::stringstream ss;
	ss << "openapoc_test_lab_assignment-" << std::this_thread::get_id();
	auto tempPath = fs::temp_directory_path() / ss.str();
	OpenApoc::UString pathString(tempPath.string());

	LogInfo("Saving state to \"{0}\"", pathString);
	if (!state->saveGame(pathString))
	{
		LogError("Failed to save gamestate");
		return false;
	}

	auto loadedState = OpenApoc::mksp<OpenApoc::GameState>();
	if (!loadedState->loadGame(pathString))
	{
		LogError("Failed to load gamestate");
		fs::remove(tempPath);
		return false;
	}

	fs::remove(tempPath);

	OpenApoc::StateRef<OpenApoc::Agent> loadedScientist{loadedState.get(), scientistId};
	OpenApoc::StateRef<OpenApoc::Lab> loadedLab{loadedState.get(), labId};

	if (!loadedScientist)
	{
		LogError("Scientist not found in loaded state");
		return false;
	}
	if (!loadedLab)
	{
		LogError("Lab not found in loaded state");
		return false;
	}

	if (!loadedScientist->isAssignedToLab())
	{
		LogError("Scientist should be assigned to lab after load");
		return false;
	}
	if (loadedScientist->lab_assigned != loadedLab)
	{
		LogError("Scientist's lab_assigned should point to the lab after load");
		return false;
	}

	bool found = false;
	for (const auto &a : loadedLab->assigned_agents)
	{
		if (a.id == scientistId)
		{
			found = true;
			break;
		}
	}
	if (!found)
	{
		LogError("Scientist should be in lab's assigned_agents list after load");
		return false;
	}

	LogInfo("Lab assignment serialization test passed");
	return true;
}

static bool test_base_destruction_removes_occupants(OpenApoc::sp<OpenApoc::GameState> state)
{
	LogInfo("Testing base destruction removes occupants...");

	auto building = ensureSecondBase(state);
	if (!building || !building->base)
	{
		LogError("Failed to create second base for destruction test");
		return false;
	}

	OpenApoc::StateRef<OpenApoc::Agent> agent;
	for (auto &entry : state->agents)
	{
		if (entry.second->owner == state->getPlayer() && !entry.second->isDead())
		{
			agent = {state.get(), entry.first};
			break;
		}
	}
	OpenApoc::StateRef<OpenApoc::Vehicle> vehicle;
	for (auto &entry : state->vehicles)
	{
		if (entry.second->owner == state->getPlayer() && !entry.second->isDead())
		{
			vehicle = {state.get(), entry.first};
			break;
		}
	}
	if (!agent || !vehicle)
	{
		LogError("No player agent or vehicle found for base destruction test");
		return false;
	}

	if (agent->currentBuilding)
	{
		agent->currentBuilding->currentAgents.erase(agent);
		agent->currentBuilding.clear();
	}
	agent->enterBuilding(*state, building);

	if (vehicle->currentBuilding)
	{
		vehicle->currentBuilding->currentVehicles.erase(vehicle);
		vehicle->currentBuilding.clear();
	}
	vehicle->enterBuilding(*state, building);

	auto base = building->base;
	base->die(*state, false);

	if (!agent->isDead() || !vehicle->isDead() || agent->currentBuilding ||
	    vehicle->currentBuilding)
	{
		LogError("Base occupants were not killed and detached during destruction");
		return false;
	}

	LogInfo("Base destruction removes occupants test passed");
	return true;
}

static bool test_lab_demolition_removes_registered_lab(OpenApoc::sp<OpenApoc::GameState> state)
{
	LogInfo("Testing laboratory demolition removes registered lab...");

	for (auto &baseEntry : state->player_bases)
	{
		for (auto &facility : baseEntry.second->facilities)
		{
			if (!facility->lab || facility->buildTime > 0 ||
			    baseEntry.second->canDestroyFacility(*state, facility->pos) !=
			        OpenApoc::Base::BuildError::NoError)
			{
				continue;
			}

			const auto labId = facility->lab.id;
			const auto facilityPosition = facility->pos;
			baseEntry.second->destroyFacility(*state, facilityPosition);
			if (state->research.labs.find(labId) != state->research.labs.end())
			{
				LogError("Demolished lab {0} remains registered", labId);
				return false;
			}
			if (baseEntry.second->getFacility(facilityPosition))
			{
				LogError("Demolished laboratory facility remains in the base");
				return false;
			}

			LogInfo("Laboratory demolition removes registered lab test passed");
			return true;
		}
	}

	LogError("No destructible completed laboratory found");
	return false;
}

static bool
test_dimension_gate_arrival_mission_is_protected(OpenApoc::sp<OpenApoc::GameState> state)
{
	LogInfo("Testing dimension-gate arrival mission protection...");

	OpenApoc::StateRef<OpenApoc::Vehicle> vehicle;
	for (auto &entry : state->vehicles)
	{
		if (entry.second->owner == state->getPlayer() && entry.second->hasEngine() &&
		    !entry.second->isDead())
		{
			vehicle = {state.get(), entry.first};
			break;
		}
	}
	if (!vehicle)
	{
		LogError("No powered player vehicle found for dimension-gate test");
		return false;
	}

	const bool wasBetweenDimensions = vehicle->betweenDimensions;
	const auto oldMissions = vehicle->missions;
	vehicle->missions.clear();
	vehicle->missions.push_back(
	    OpenApoc::VehicleMission::arriveFromDimensionGate(*state, *vehicle, 1));
	vehicle->betweenDimensions = true;

	const bool orderAccepted =
	    vehicle->setMission(*state, OpenApoc::VehicleMission::patrol(*state, *vehicle));
	const bool arrivalPreserved =
	    vehicle->missions.size() == 1 &&
	    vehicle->missions.front().type ==
	        OpenApoc::VehicleMission::MissionType::ArriveFromDimensionGate;

	vehicle->missions = oldMissions;
	vehicle->betweenDimensions = wasBetweenDimensions;

	if (orderAccepted || !arrivalPreserved)
	{
		LogError("An order replaced the protected dimension-gate arrival mission");
		return false;
	}

	LogInfo("Dimension-gate arrival mission protection test passed");
	return true;
}

static bool test_goto_portal_accepts_any_active_gate(OpenApoc::sp<OpenApoc::GameState> state)
{
	LogInfo("Testing GotoPortal accepts any active dimension gate...");

	auto city = state->current_city;
	const auto firstPosition = OpenApoc::Vec3<int>{2, 2, city->map->size.z - 1};
	const auto secondPosition = OpenApoc::Vec3<int>{4, 2, city->map->size.z - 1};
	auto firstPortal = city->placeDoodad(
	    {state.get(), "DOODAD_6_DIMENSION_GATE"},
	    OpenApoc::Vec3<float>{firstPosition} + OpenApoc::Vec3<float>{0.5f, 0.5f, 0.5f});
	auto secondPortal = city->placeDoodad(
	    {state.get(), "DOODAD_6_DIMENSION_GATE"},
	    OpenApoc::Vec3<float>{secondPosition} + OpenApoc::Vec3<float>{0.5f, 0.5f, 0.5f});
	city->portals.push_back(firstPortal);
	city->portals.push_back(secondPortal);

	auto vehicle = OpenApoc::mksp<OpenApoc::Vehicle>();
	vehicle->type = {state.get(), "VEHICLETYPE_BIOTRANS"};
	vehicle->owner = state->getPlayer();
	vehicle->city = city;
	vehicle->name = "Dimension gate regression vehicle";
	vehicle->health = vehicle->type->health;
	vehicle->position = OpenApoc::Vec3<float>{secondPosition} +
	                    OpenApoc::Vec3<float>{0.5f, 0.5f, 0.5f};
	city->map->addObjectToMap(*state, vehicle);

	auto mission = OpenApoc::VehicleMission::gotoPortal(*state, *vehicle, firstPosition);
	const bool finishedAtOtherPortal = mission.isFinished(*state, *vehicle, false);

	vehicle->removeFromMap(*state);
	city->portals.erase(
	    std::remove_if(city->portals.begin(), city->portals.end(), [&](const auto &portal) {
		    return portal.get() == firstPortal.get() || portal.get() == secondPortal.get();
	    }),
	    city->portals.end());
	firstPortal->remove(*state);
	secondPortal->remove(*state);

	if (!finishedAtOtherPortal)
	{
		LogError("GotoPortal ignored a different active gate occupied by the vehicle");
		return false;
	}

	LogInfo("GotoPortal accepts any active dimension gate test passed");
	return true;
}

static bool
test_attack_vehicle_finishes_when_target_changes_city(OpenApoc::sp<OpenApoc::GameState> state)
{
	LogInfo("Testing cross-city vehicle attack mission completion...");

	OpenApoc::StateRef<OpenApoc::Vehicle> target;
	for (const auto &entry : state->vehicles)
	{
		if (!entry.second->isDead() && entry.second->tileObject)
		{
			target = {state.get(), entry.first};
			break;
		}
	}
	if (!target)
	{
		LogError("No on-map vehicle found for cross-city attack mission test");
		return false;
	}

	OpenApoc::Vehicle attacker;
	for (const auto &entry : state->cities)
	{
		if (entry.first != target->city.id)
		{
			attacker.city = {state.get(), entry.first};
			break;
		}
	}
	if (!attacker.city)
	{
		LogError("No second city found for cross-city attack mission test");
		return false;
	}

	auto mission = OpenApoc::VehicleMission::attackVehicle(*state, attacker, target);
	if (!mission.isFinished(*state, attacker, false))
	{
		LogError("Vehicle attack mission remained active after its target changed city");
		return false;
	}

	LogInfo("Cross-city vehicle attack mission completion test passed");
	return true;
}

static bool test_research_screen_allows_assigned_agent_away_from_base(
    OpenApoc::sp<OpenApoc::GameState> state)
{
	LogInfo("Testing research screen with an assigned agent away from base...");

	OpenApoc::sp<OpenApoc::Facility> workshop;
	for (const auto &facility : state->current_base->facilities)
	{
		if (facility->buildTime == 0 && facility->lab &&
		    facility->lab->type == OpenApoc::ResearchTopic::Type::Engineering)
		{
			workshop = facility;
			break;
		}
	}
	auto engineer = findScientist(state, OpenApoc::AgentType::Role::Engineer);
	if (!workshop || !engineer)
	{
		LogError("No completed workshop or unassigned engineer found");
		return false;
	}

	const auto oldCurrentBuilding = engineer->currentBuilding;
	engineer->lab_assigned = workshop->lab;
	workshop->lab->assigned_agents.push_back(engineer);
	engineer->currentBuilding.clear();

	auto screen = OpenApoc::mksp<OpenApoc::ResearchScreen>(state, workshop);
	screen->begin();

	engineer->currentBuilding = oldCurrentBuilding;
	OpenApoc::Lab::removeAgent(workshop->lab, engineer);

	LogInfo("Research screen allows assigned agent away from base test passed");
	return true;
}

static bool
test_ufo8_hanging_feature_does_not_require_support(OpenApoc::sp<OpenApoc::GameState> state)
{
	LogInfo("Testing UFO8 hanging feature support metadata...");

	OpenApoc::BattleMapTileset tileset;
	if (!tileset.loadTileset(*state, OpenApoc::BattleMapTileset::getTilesetPath() + "/58ufo8"))
	{
		LogError("Failed to load UFO8 battle-map tileset");
		return false;
	}
	const auto feature = tileset.map_part_types.find("BATTLEMAPPART_58ufo8_FT_77");
	if (feature == tileset.map_part_types.end() || !feature->second->floating)
	{
		LogError("UFO8 FT_77 still requires structural support");
		return false;
	}

	LogInfo("UFO8 hanging feature support metadata test passed");
	return true;
}

static bool test_kneeling_runner_stands_before_moving(OpenApoc::sp<OpenApoc::GameState> state)
{
	LogInfo("Testing kneeling runner movement startup...");

	OpenApoc::StateRef<OpenApoc::Agent> soldier;
	for (auto &entry : state->agents)
	{
		if (entry.second->owner == state->getPlayer() &&
		    entry.second->type->role == OpenApoc::AgentType::Role::Soldier &&
		    entry.second->isBodyStateAllowed(OpenApoc::BodyState::Kneeling) &&
		    entry.second->isBodyStateAllowed(OpenApoc::BodyState::Standing) &&
		    entry.second->isMovementStateAllowed(OpenApoc::MovementState::Running))
		{
			soldier = {state.get(), entry.first};
			break;
		}
	}
	if (!soldier)
	{
		LogError("No player soldier can kneel, stand, and run");
		return false;
	}

	OpenApoc::BattleUnit unit;
	unit.agent = soldier;
	unit.current_body_state = OpenApoc::BodyState::Kneeling;
	unit.target_body_state = OpenApoc::BodyState::Kneeling;
	unit.current_movement_state = OpenApoc::MovementState::None;
	unit.movement_mode = OpenApoc::MovementMode::Running;
	unit.missions.emplace_back(OpenApoc::BattleUnitMission::gotoLocation(unit, {1, 1, 1}));

	unit.startMoving(*state);
	if (unit.target_body_state != OpenApoc::BodyState::Standing ||
	    unit.missions.front()->targetBodyState != OpenApoc::BodyState::Standing ||
	    unit.current_movement_state != OpenApoc::MovementState::None)
	{
		LogError("Kneeling runner did not request standing before movement");
		return false;
	}

	LogInfo("Kneeling runner movement startup test passed");
	return true;
}

static bool test_item_falling_below_map_is_not_an_error(OpenApoc::sp<OpenApoc::GameState> state)
{
	LogInfo("Testing item falling below battlescape boundary...");

	auto previousBattle = state->current_battle;
	auto battle = OpenApoc::mksp<OpenApoc::Battle>();
	battle->mode = OpenApoc::Battle::Mode::RealTime;
	battle->map = OpenApoc::mkup<OpenApoc::TileMap>(
	    OpenApoc::Vec3<int>{3, 3, 1}, OpenApoc::Vec3<float>{1, 1, 1},
	    OpenApoc::Vec3<int>{32, 32, 16},
	    std::vector<std::set<OpenApoc::TileObject::Type>>{
	        {OpenApoc::TileObject::Type::Item, OpenApoc::TileObject::Type::Shadow}});
	state->current_battle = battle;

	auto battleItem = OpenApoc::mksp<OpenApoc::BattleItem>();
	battleItem->item = OpenApoc::mksp<OpenApoc::AEquipment>();
	battleItem->item->type = {state.get(), state->agent_equipment.begin()->first};
	battleItem->position = {1.5f, 1.5f, 0.01f};
	battleItem->velocity = {0.0f, 0.0f, -10.0f};
	battleItem->falling = true;
	battle->items.push_back(battleItem);
	battle->map->addObjectToMap(battleItem);

	bool loggedError = false;
	auto previousLogger = OpenApoc::getLogCallback();
	OpenApoc::setLogCallback([&](OpenApoc::LogLevel level, OpenApoc::UString prefix,
	                               const OpenApoc::UString &text)
	{
		if (level == OpenApoc::LogLevel::Error)
		{
			loggedError = true;
		}
		previousLogger(level, prefix, text);
	});
	battleItem->update(*state, 1);
	OpenApoc::setLogCallback(previousLogger);
	state->current_battle = previousBattle;

	if (loggedError || !battle->items.empty() || battleItem->tileObject)
	{
		LogError("Below-map item was not removed quietly");
		return false;
	}

	LogInfo("Below-map item removal test passed");
	return true;
}

int main(int argc, char **argv)
{
	OpenApoc::config().addPositionalArgument("common", "Common gamestate to load");
	OpenApoc::config().addPositionalArgument("gamestate", "Gamestate to load");

	if (OpenApoc::config().parseOptions(argc, argv))
	{
		return EXIT_FAILURE;
	}

	auto gamestate_name = OpenApoc::config().getString("gamestate");
	if (gamestate_name.empty())
	{
		std::cerr << "Must provide gamestate\n";
		OpenApoc::config().showHelp();
		return EXIT_FAILURE;
	}
	auto common_name = OpenApoc::config().getString("common");
	if (common_name.empty())
	{
		std::cerr << "Must provide common gamestate\n";
		OpenApoc::config().showHelp();
		return EXIT_FAILURE;
	}

	OpenApoc::Framework fw("OpenApoc", false);

	LogInfo("Loading common gamestate \"{0}\"", common_name);

	auto state = OpenApoc::mksp<OpenApoc::GameState>();
	if (!state->loadGame(common_name))
	{
		LogError("Failed to load common gamestate");
		return EXIT_FAILURE;
	}

	LogInfo("Loading gamestate \"{0}\"", gamestate_name);
	if (!state->loadGame(gamestate_name))
	{
		LogError("Failed to load supplied gamestate");
		return EXIT_FAILURE;
	}

	// Start and init the game to have agents and labs available
	state->loadGame(common_name);
	state->loadGame(gamestate_name);
	state->startGame();
	state->initState();
	state->fillPlayerStartingProperty();

	if (!test_lab_assignment_basic(state))
	{
		LogError("Basic lab assignment test failed");
		return EXIT_FAILURE;
	}

	// We can re-use the state so long as we don't end up transferring/killing more scientists than
	// we start with

	if (!test_transfer_removes_from_lab(state))
	{
		LogError("Transfer removes from lab test failed");
		return EXIT_FAILURE;
	}

	if (!test_die_removes_from_lab(state))
	{
		LogError("Die removes from lab test failed");
		return EXIT_FAILURE;
	}

	if (!test_lab_assignment_serialization(state))
	{
		LogError("Lab assignment serialization test failed");
		return EXIT_FAILURE;
	}

	if (!test_base_destruction_removes_occupants(state))
	{
		LogError("Base destruction removes occupants test failed");
		return EXIT_FAILURE;
	}

	if (!test_lab_demolition_removes_registered_lab(state))
	{
		LogError("Laboratory demolition removes registered lab test failed");
		return EXIT_FAILURE;
	}

	if (!test_dimension_gate_arrival_mission_is_protected(state))
	{
		LogError("Dimension-gate arrival mission protection test failed");
		return EXIT_FAILURE;
	}

	if (!test_goto_portal_accepts_any_active_gate(state))
	{
		LogError("GotoPortal accepts any active dimension gate test failed");
		return EXIT_FAILURE;
	}

	if (!test_attack_vehicle_finishes_when_target_changes_city(state))
	{
		LogError("Cross-city vehicle attack mission completion test failed");
		return EXIT_FAILURE;
	}

	if (!test_research_screen_allows_assigned_agent_away_from_base(state))
	{
		LogError("Research screen assigned-away-agent test failed");
		return EXIT_FAILURE;
	}

	if (!test_ufo8_hanging_feature_does_not_require_support(state))
	{
		LogError("UFO8 hanging feature support metadata test failed");
		return EXIT_FAILURE;
	}

	if (!test_kneeling_runner_stands_before_moving(state))
	{
		LogError("Kneeling runner movement startup test failed");
		return EXIT_FAILURE;
	}

	if (!test_item_falling_below_map_is_not_an_error(state))
	{
		LogError("Below-map battle item handling test failed");
		return EXIT_FAILURE;
	}

	LogInfo("test_lab_assignment success - all tests passed");
	return EXIT_SUCCESS;
}
