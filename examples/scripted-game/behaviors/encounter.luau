--!strict
-- Separately authored reference, not generated or round-tripped from the graph.
return function(config: Config, state: State, event: Event, api: Api)
    local function keepAmount(input: number): number
        local amount = input
        -- This line lets the debugger demonstrate a relocated breakpoint.
        amount += 1
        return amount - 1
    end

    local amount = event.Amount
    amount = keepAmount(amount)
    state.Interactions += event.Amount
    if state.Interactions >= 2 and not state.OpenRequested then
        local result = api.RequestDoorOpen(event.Target, amount)
        if result.Status == "Accepted" then
            state.OpenRequested = true
        end
    end
end
