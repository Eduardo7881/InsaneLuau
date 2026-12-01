local Player = game.Players.LocalPlayer
local RunService = game.RunService
local Workspace = game.Workspace
local RS = game.ReplicatedStorage
local Lighting = game.Lighting

Lighting.ClockTime = 3.14
workspace.Part.Parent = RS

RunService.Heartbeat:Connect(function(dt)
    print(tostring(dt))
end)
