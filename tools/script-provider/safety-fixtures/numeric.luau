--!strict
-- Amounts 1-9 fault. Amount 7 passes a table where RequestDoorOpen declares
-- EntityRef, and 9 passes Power 11 outside its declared [1, 10]; 10 completes.
return function(config: Config, state: State, event: Event, api: Api)
    state.Interactions = 1
    api.RequestSignal(true)
    api.RequestDoorOpen(event.Target, 1)
    if event.Amount == 1 then state.Interactions = 1.5
    elseif event.Amount == 2 then state.Interactions = 0/0
    elseif event.Amount == 3 then state.Interactions = 1/0
    elseif event.Amount == 4 then state.Interactions = -1
    elseif event.Amount == 5 then state.Interactions = 4294967296
    elseif event.Amount == 6 then state.Interactions = 101
    elseif event.Amount == 7 then api.RequestDoorOpen(({} :: any), 1)
    elseif event.Amount == 8 then api.RequestSignal((1 :: any))
    elseif event.Amount == 9 then assert(api.RequestDoorOpen(event.Target, 11).Status == "Accepted") end
end
