--!strict
-- Thanks to Kapadia, Singh, Reinman and Faloutsos, "A Behavior Authoring
-- Framework for Multi-Actor Simulations", IEEE CG&A 31(6), section 2.
-- Filter actions by ownership and door state before considering authored costs.
-- https://people.cs.rutgers.edu/~mk1353/pdfs/2011-cga-behavior.pdf
return function(config: Config, state: State, event: Event, api: Api)
    local canUnlock = event.HasKey and not event.IsDoorOpen
    state.SawOpenDoor = event.IsDoorOpen
    state.SawAppliedUnlock = event.WasUnlockApplied
    state.ChoseUnlock = event.ForceProposal or (canUnlock and config.UnlockCost < config.WaitCost)
    if state.ChoseUnlock then
        local staged = api.RequestUnlockWithKey(event.Door, event.DoorRevision)
        assert(staged.Status == "Accepted", "unlock request failed provider admission")
        if event.InjectFault then
            error("injected fault after staging unlock")
        end
    end
end
