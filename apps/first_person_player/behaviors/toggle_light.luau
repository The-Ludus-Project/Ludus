--!strict
return function(_config: Config, state: State, event: Event, api: Api)
    if api.ToggleLight(event.Light).Status == "Accepted" then
        state.HasInteracted = true
    end
end
