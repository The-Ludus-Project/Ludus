--!strict
-- `any` hides these values from strict analysis, so only the runtime checks can reject them.
return function(config: Config, state: State, event: Event, api: Api)
    local untyped: any = api
    if event.Mode == 1 then
        untyped.Paint("door/north", "material/unknown")
    elseif event.Mode == 2 then
        untyped.Paint("door/unknown", "material/brass")
    elseif event.Mode == 3 then
        untyped.Paint("door/north", "mesh/handle")
    elseif event.Mode == 4 then
        untyped.Paint(event.Target, "material/brass")
    elseif event.Mode == 5 then
        untyped.Open("door/north")
    elseif event.Mode == 6 then
        untyped.Attach(7)
    end
    state.Accepted += 1
end
