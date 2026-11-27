Scriptname SCISSORS:SpawnMarker extends ObjectReference
{Placed by the explosion of a spawn grenade or a spawner pistol shot. Spawns one actor where it landed and
stays, disabled, while he lives.

The actor is placed disabled and, before he is enabled, taken out of every faction into the neutral
SpawnedFaction and made Unaggressive, so he never starts a fight. Nothing touches his health, essential
or protected state, so he takes every hit and can die. What he does once attacked is SCISSORS'
SpawnedNpcReaction, which SCISSORS keeps in the Reaction value on the player: 0 fights back, 1 runs away,
2 stays passive. It is read at his spawn and each time he enters combat.

A grenade's marker names its actor (SpawnPlugin, SpawnFormID). The pistol's marker carries the whole
table (TablePlugins, TableFormIDs) and takes the row SCISSORS' SpawnerPistolNpc keeps in TableRow on
the player. Forms are looked up by plugin, so a DLC row spawns nothing when that DLC is not loaded.}

String Property SpawnPlugin Auto Const
Int Property SpawnFormID Auto Const
String[] Property TablePlugins Auto Const
Int[] Property TableFormIDs Auto Const
ActorValue Property TableRow Auto Const
ActorValue Property Reaction Auto Const Mandatory
Faction Property SpawnedFaction Auto Const Mandatory

Actor Spawned

Event OnInit()
	Disable(false)
	Form base = SpawnForm()
	If base
		Spawned = PlaceAtMe(base, 1, false, true, false) as Actor
	EndIf
	If !Spawned
		Debug.Trace("SCISSORS spawn: nothing to spawn from " + base, 1)
		Delete()
		Return
	EndIf
	Spawned.RemoveFromAllFactions()
	Spawned.AddToFaction(SpawnedFaction)
	Spawned.SetValue(Game.GetAggressionAV(), 0)
	React(Spawned, false)
	RegisterForRemoteEvent(Spawned, "OnCombatStateChanged")
	RegisterForRemoteEvent(Spawned, "OnDeath")
	Spawned.Enable(false)
EndEvent

Form Function SpawnForm()
	If TablePlugins && TablePlugins.Length > 0
		int row = Game.GetPlayer().GetValue(TableRow) as int
		If row < 0 || row >= TablePlugins.Length
			row = 0
		EndIf
		Return Game.GetFormFromFile(TableFormIDs[row], TablePlugins[row])
	EndIf
	Return Game.GetFormFromFile(SpawnFormID, SpawnPlugin)
EndFunction

Event Actor.OnCombatStateChanged(Actor akSender, Actor akTarget, int aeCombatState)
	If aeCombatState != 0
		React(akSender, true)
	EndIf
EndEvent

Event Actor.OnDeath(Actor akSender, Actor akKiller)
	UnregisterForAllRemoteEvents()
	Spawned = None
	Delete()
EndEvent

; Confidence 0 is Cowardly (he flees when attacked), 2 Average.
Function React(Actor npc, bool inCombat)
	int mode = Game.GetPlayer().GetValue(Reaction) as int
	If mode == 1
		npc.SetValue(Game.GetConfidenceAV(), 0)
	Else
		npc.SetValue(Game.GetConfidenceAV(), 2)
	EndIf
	If inCombat && mode == 2
		npc.StopCombat()
		npc.StopCombatAlarm()
	ElseIf inCombat
		npc.EvaluatePackage(false)
	EndIf
EndFunction
