rdsfils <- list.files("./inst/bench/data", pattern = "rds$", full.name = TRUE)

library(indexrds)


res <- lapply(rdsfils, function(fl) {
    gc()
    full <- system.time({index <- indexRDS(rdsfils[1])})
    index <- system.time({full <- readRDS(rdsfils[1])})
    data.frame(file = fl, size = file.info(fl)$size, full_load = full[["elapsed"]], index = index[["elapsed"]])
})
