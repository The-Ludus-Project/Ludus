--!strict
return function(config: Config, state: State, event: Event, api: Api)
    local finish = config.Finish
    local result = api.Paint(config.Home, finish)
    if event.Mode == 1 then
        local other = "door/south"
        result = api.Paint(other, "material/paint")
    elseif event.Mode == 2 then
        result = api.Attach(if event.Target then "mesh/handle" else "material/paint")
    end
    if result.Status == "Accepted" then
        state.Accepted += 1
    end
end
