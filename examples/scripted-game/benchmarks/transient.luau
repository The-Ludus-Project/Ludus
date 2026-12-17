--!strict
-- S7 heap-peak fixture: short-lived VM allocations inside one invocation.
-- Growing the local array reallocates its storage, so the old and new parts are
-- live together for a moment; the array is garbage once the handler returns.
return function(config: Config, state: State, event: Event, api: Api)
    local values: { number } = {}
    for i = 1, 4096 do
        values[i] = i
    end
end
