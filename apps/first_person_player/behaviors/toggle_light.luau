--!strict
return function(_config: Config, state: State, event: Event, api: Api)
    if api.ToggleLight(event.Light).Status == "Accepted" then
        state.HasInteracted = true
        Debug.Print("Light toggled")
        Debug.Watch("interacted", "Has interacted", state.HasInteracted)
    end
end
