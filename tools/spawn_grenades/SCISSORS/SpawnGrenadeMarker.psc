Scriptname SCISSORS:SpawnGrenadeMarker extends ObjectReference
{Placed by a spawn grenade's explosion. Spawns one actor at the impact point and stays, disabled, while he lives.
His base record makes him neutral and unaggressive, never essential or protected, so he never starts a fight,
takes every hit and can die. What he does once attacked is SCISSORS' SpawnedNpcReaction, which SCISSORS keeps
in the Reaction value on the player: 0 fights back, 1 runs away, 2 stays passive. It is read each time he
enters combat, so a change applies at his next fight.}

ActorBase Property ActorToSpawn Auto Const Mandatory
ActorValue Property Reaction Auto Const Mandatory

Actor Spawned

Event OnInit()
	Disable(false)
	Spawned = PlaceActorAtMe(ActorToSpawn, 4, None)
	If !Spawned
		Delete()
		Return
	EndIf
	RegisterForRemoteEvent(Spawned, "OnCombatStateChanged")
	RegisterForRemoteEvent(Spawned, "OnDeath")
	React(Spawned, false)
EndEvent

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

; Confidence 0 is Cowardly (he flees when attacked), 2 Average, his record's own value.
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
