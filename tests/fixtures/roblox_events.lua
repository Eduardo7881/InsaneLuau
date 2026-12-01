local Players = game:GetService("Players")
local RunService = game:GetService("RunService")

local tracked = {}

local function trackPlayer(player)
    local character = player.Character or player.CharacterAdded:Wait()
    local root = character:WaitForChild("HumanoidRootPart")
    tracked[player.UserId] = root
end

Players.PlayerAdded:Connect(trackPlayer)

Players.PlayerRemoving:Connect(function(player)
    tracked[player.UserId] = nil
end)

RunService.Heartbeat:Connect(function(deltaTime)
    for userId, root in pairs(tracked) do
        if root.Parent == nil then
            tracked[userId] = nil
        end
    end
end)

return tracked
