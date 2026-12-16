--!strict
return function(config: Config, state: State, event: Event, api: Api)
    state.Interactions = 1
    api.RequestSignal(true)
    -- Amount 2 overflows the stack; every other amount exceeds the safepoint limit.
    if event.Amount == 2 then
        local function recurse(): number return recurse() + 1 end
        recurse()
    end
    while true do end
end
