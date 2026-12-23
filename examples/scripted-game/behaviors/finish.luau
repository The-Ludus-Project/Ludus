--!strict
-- Runs once when the World loads. "Copper fixture trim" comes from assets/catalog.json.
return function(_config: Config, _state: State, _event: Event, api: Api)
    api.RequestDoorFinish("door/entrance", "material/7eb29628-9cf9-5e30-acff-8f7aa76a11f5")
end
