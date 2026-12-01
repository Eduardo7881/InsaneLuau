local function produce()
    return 10, 20
end

local first, second = produce()

local function forward(...)
    return ...
end

return first, second, forward(30, 40)
