--!strict
-- One immutable encounter shared by two live providers. Effects are staged before
-- the bounded work, so a provider that exceeds its safepoint limit must discard them.
return function(config: Config, state: State, event: Event, api: Api)
    assert(api.RequestSignal(true).Status == "Accepted")
    state.Interactions += event.Amount
    if state.Interactions >= config.Threshold and not state.OpenRequested then
        if api.RequestDoorOpen(event.Target, event.Amount).Status == "Accepted" then
            state.OpenRequested = true
        end
    end
    if state.Interactions >= 50 then
        local work = 0
        for i = 1, 4096 do work += i end
        assert(work > 0)
    end
end
