--!strict
return function(config: Config, state: State, event: Event, api: Api)
    state.Interactions += event.Amount
    Debug.Print("Interacted")
    Debug.Watch("hits", "Hits", 0, "times")
    Debug.Watch("hits", "Hits", state.Interactions, "times")
    Debug.Watch("open", "Open", state.OpenRequested)
    Debug.Watch("state", "State", "ready")
    Debug.Clear("state")
    if event.Amount == 2 then
        return
    end
    api.RequestSignal(state.Interactions >= config.Threshold)
end
