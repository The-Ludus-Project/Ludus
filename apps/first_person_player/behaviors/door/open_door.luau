--!strict
-- The door opens on this interaction. Earlier interactions only change the lamp.
local INTERACTIONS_TO_OPEN = 2

return function(_config: Config, state: State, event: Event, api: Api)
    if state.IsOpen then
        return
    end
    state.Interactions = state.Interactions + 1
    api.ToggleLight(event.Light)
    if state.Interactions >= INTERACTIONS_TO_OPEN then
        state.IsOpen = api.OpenDoor().Status == "Accepted"
    end
    Debug.Watch("interactions", "Interactions", state.Interactions)
    Debug.Watch("open", "Door open", state.IsOpen)
end
